#include "shell/network/qr_scan.h"

#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/sys/secure_wipe.h"
#include "shell/network/enterprise_certificate.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <unistd.h>
#include <utility>

namespace qr_scan {

  namespace {

    constexpr int kResultFd = 3;
    constexpr std::size_t kMaxResultBytes = 64U << 10;
    constexpr auto kImageTimeout = std::chrono::seconds(15);

    std::string textOf(const nlohmann::json& object, const char* key) {
      const auto it = object.find(key);
      return it != object.end() && it->is_string() ? it->get<std::string>() : std::string{};
    }

    std::optional<Security> securityOf(const std::string& name) {
      if (name == "wpa") {
        return Security::Wpa;
      }
      if (name == "wep") {
        return Security::Wep;
      }
      if (name == "sae") {
        return Security::Sae;
      }
      if (name == "nopass") {
        return Security::Nopass;
      }
      if (name == "eap") {
        return Security::Eap;
      }
      return std::nullopt;
    }

    std::string errorName(std::string_view json) {
      const nlohmann::json root = nlohmann::json::parse(json, nullptr, false);
      return root.is_object() ? textOf(root, "error") : std::string{};
    }

    Result failed(std::string error) {
      Result result;
      result.kind = Result::Kind::Failed;
      result.error = std::move(error);
      return result;
    }

    Result found(Payload payload) {
      Result result;
      result.kind = Result::Kind::Found;
      result.payload = std::move(payload);
      return result;
    }

    void wipeRun(process::RunResult& run) {
      util::secureWipe(run.out);
      util::secureWipe(run.err);
      for (auto& entry : run.extraOutputs) {
        util::secureWipe(entry.second);
      }
    }

  } // namespace

  void Payload::wipe() {
    util::secureWipe(ssid);
    util::secureWipe(text);
    if (password.has_value()) {
      util::secureWipe(*password);
      password.reset();
    }
    if (eap.has_value()) {
      util::secureWipe(eap->method);
      util::secureWipe(eap->anonymousIdentity);
      util::secureWipe(eap->identity);
      eap.reset();
    }
  }

  std::optional<Payload> parsePayload(std::string_view json) {
    nlohmann::json root = nlohmann::json::parse(json, nullptr, false);
    if (!root.is_object() || root.contains("error")) {
      return std::nullopt;
    }
    const auto wipePassword = [&root] {
      if (const auto it = root.find("password"); it != root.end() && it->is_string()) {
        util::secureWipe(it->get_ref<std::string&>());
      }
    };
    const std::string kind = textOf(root, "kind");
    Payload payload;
    if (kind == "text") {
      payload.kind = Payload::Kind::Text;
      payload.text = textOf(root, "text");
      return payload;
    }
    if (kind != "wifi") {
      return std::nullopt;
    }
    payload.kind = Payload::Kind::Wifi;
    payload.ssid = textOf(root, "ssid");
    const auto security = securityOf(textOf(root, "security"));
    if (payload.ssid.empty() || !security.has_value()) {
      wipePassword();
      return std::nullopt;
    }
    payload.security = *security;
    if (const auto it = root.find("password"); it != root.end() && it->is_string()) {
      payload.password = it->get<std::string>();
    }
    wipePassword();
    if (const auto it = root.find("hidden"); it != root.end() && it->is_boolean()) {
      payload.hidden = it->get<bool>();
    }
    if (const auto it = root.find("eap"); it != root.end() && it->is_object()) {
      payload.eap = EapInfo{
          .method = textOf(*it, "method"),
          .anonymousIdentity = textOf(*it, "anonymous_identity"),
          .identity = textOf(*it, "identity"),
      };
    }
    return payload;
  }

  Result resultFromCameraRun(process::RunResult& run, bool invalidPreview) {
    Result result;
    if (invalidPreview) {
      result = failed("invalid-preview");
    } else {
      const auto line = std::ranges::find(run.extraOutputs, kResultFd, &std::pair<int, std::string>::first);
      if (line == run.extraOutputs.end() || line->second.empty()) {
        result = failed("no-result");
      } else if (auto payload = parsePayload(line->second); payload.has_value()) {
        result = found(std::move(*payload));
      } else if (const std::string name = errorName(line->second); name == "no-camera") {
        result.kind = Result::Kind::NoCamera;
      } else {
        result = failed(name.empty() ? "no-result" : name);
      }
    }
    wipeRun(run);
    return result;
  }

  Result resultFromImageRun(process::RunResult& run) {
    Result result;
    if (run.timedOut) {
      result = failed("timeout");
    } else if (run.exitCode == 0) {
      auto payload = parsePayload(run.out);
      result = payload.has_value() ? found(std::move(*payload)) : failed("no-result");
    } else if (const std::string name = errorName(run.out); run.exitCode == 2 || name == "not-found") {
      result.kind = Result::Kind::NotFound;
    } else {
      result = failed(name.empty() ? "failed" : name);
    }
    wipeRun(run);
    return result;
  }

  FrameReader::Status FrameReader::feed(std::string_view chunk) {
    if (m_invalid) {
      return Status::Invalid;
    }
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(chunk.data());
    std::size_t pos = 0;
    while (pos < chunk.size()) {
      if (m_headerFill < sizeof(m_header)) {
        const std::size_t take = std::min(sizeof(m_header) - m_headerFill, chunk.size() - pos);
        std::memcpy(m_header + m_headerFill, bytes + pos, take);
        m_headerFill += take;
        pos += take;
        if (m_headerFill < sizeof(m_header)) {
          break;
        }
        const auto word = [this](std::size_t at) {
          return static_cast<std::uint64_t>(m_header[at]) | (static_cast<std::uint64_t>(m_header[at + 1]) << 8)
                 | (static_cast<std::uint64_t>(m_header[at + 2]) << 16)
                 | (static_cast<std::uint64_t>(m_header[at + 3]) << 24);
        };
        const std::uint64_t width = word(0);
        const std::uint64_t height = word(4);
        if (width == 0 || height == 0 || width > kMaxPreviewSide || height > kMaxPreviewSide
            || sizeof(m_header) + width * height > kMaxPreviewPacketBytes) {
          m_invalid = true;
          return Status::Invalid;
        }
        m_width = static_cast<int>(width);
        m_height = static_cast<int>(height);
        m_gray.resize(static_cast<std::size_t>(width * height));
        m_grayFill = 0;
      }
      const std::size_t take = std::min(m_gray.size() - m_grayFill, chunk.size() - pos);
      std::memcpy(m_gray.data() + m_grayFill, bytes + pos, take);
      m_grayFill += take;
      pos += take;
      if (m_grayFill == m_gray.size()) {
        m_ready.swap(m_gray);
        m_readyWidth = m_width;
        m_readyHeight = m_height;
        m_hasReady = true;
        m_headerFill = 0;
        m_grayFill = 0;
      }
    }
    return Status::Ok;
  }

  std::optional<Frame> FrameReader::take() {
    if (!m_hasReady) {
      return std::nullopt;
    }
    m_hasReady = false;
    Frame frame;
    frame.width = m_readyWidth;
    frame.height = m_readyHeight;
    frame.rgba.resize(m_ready.size() * 4);
    for (std::size_t i = 0; i < m_ready.size(); ++i) {
      const std::uint8_t gray = m_ready[i];
      std::uint8_t* pixel = frame.rgba.data() + i * 4;
      pixel[0] = gray;
      pixel[1] = gray;
      pixel[2] = gray;
      pixel[3] = 255;
    }
    return frame;
  }

  struct ScanSession {
    std::shared_ptr<std::atomic<bool>> cancel = std::make_shared<std::atomic<bool>>(false);
    std::atomic<bool> invalidPreview{false};
    std::mutex mutex; // guards everything below: the process callbacks and the main loop both reach it
    FrameReader reader;
    bool frameScheduled = false;
    bool closed = false;
    Scanner::FrameCallback onFrame;
    Scanner::ResultCallback onResult;
  };

  namespace {

    void deliverFrame(const std::shared_ptr<ScanSession>& session) {
      std::optional<Frame> frame;
      Scanner::FrameCallback callback;
      {
        const std::lock_guard lock(session->mutex);
        session->frameScheduled = false;
        if (session->closed) {
          return;
        }
        frame = session->reader.take();
        callback = session->onFrame;
      }
      if (frame.has_value() && callback) {
        callback(std::move(*frame));
      }
    }

    void deliverResult(const std::shared_ptr<ScanSession>& session, Result&& result) {
      Scanner::ResultCallback callback;
      {
        const std::lock_guard lock(session->mutex);
        if (session->closed) {
          result.wipe();
          return;
        }
        session->closed = true;
        callback = std::move(session->onResult);
        session->onResult = nullptr;
        session->onFrame = nullptr;
      }
      if (callback) {
        callback(std::move(result));
      }
    }

    void deliverResultLater(const std::shared_ptr<ScanSession>& session, Result result) {
      DeferredCall::callLater([session, result = std::move(result)]() mutable {
        deliverResult(session, std::move(result));
      });
    }

    void onPreviewChunk(const std::shared_ptr<ScanSession>& session, std::string_view chunk) {
      const std::lock_guard lock(session->mutex);
      if (session->closed) {
        return;
      }
      if (session->reader.feed(chunk) == FrameReader::Status::Invalid) {
        session->invalidPreview = true;
        session->cancel->store(true);
        return;
      }
      if (session->reader.hasFrame() && !session->frameScheduled) {
        session->frameScheduled = true;
        DeferredCall::callLater([session] { deliverFrame(session); });
      }
    }

    std::optional<std::string> readPicture(const std::string& path, std::string& error) {
      std::error_code code;
      const std::uintmax_t size = std::filesystem::file_size(path, code);
      if (code) {
        error = "read-failed";
        return std::nullopt;
      }
      if (size > kMaxImageBytes) {
        error = "too-large";
        return std::nullopt;
      }
      std::ifstream in(path, std::ios::binary);
      if (!in) {
        error = "read-failed";
        return std::nullopt;
      }
      return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    }

    bool helperInstalled() { return ::access(network_sign_in::kInspectHelper, X_OK) == 0; }

  } // namespace

  Scanner::~Scanner() { stop(); }

  void Scanner::stop() {
    const std::shared_ptr<ScanSession> session = std::move(m_session);
    m_session.reset();
    if (session == nullptr) {
      return;
    }
    const std::lock_guard lock(session->mutex);
    session->closed = true;
    session->onFrame = nullptr;
    session->onResult = nullptr;
    session->cancel->store(true);
  }

  void Scanner::startCamera(FrameCallback onFrame, ResultCallback onResult) {
    stop();
    auto session = std::make_shared<ScanSession>();
    session->onFrame = std::move(onFrame);
    session->onResult = std::move(onResult);
    m_session = session;
    if (!helperInstalled()) {
      deliverResultLater(session, failed("no-helper"));
      return;
    }
    process::RunOptions options;
    options.cancel = session->cancel;
    options.extraOutputs = {kResultFd};
    options.maxOutputBytes = kMaxResultBytes;
    const bool started = process::runAsync(
        std::vector<std::string>{network_sign_in::kInspectHelper, "qr-camera"},
        process::RunCallbacks{
            .stdOut = [session](std::string_view chunk) { onPreviewChunk(session, chunk); },
            .onExit =
                [session](process::RunResult run) {
                  Result result = resultFromCameraRun(run, session->invalidPreview.load());
                  DeferredCall::callLater([session, result = std::move(result)]() mutable {
                    deliverResult(session, std::move(result));
                  });
                },
        },
        std::move(options)
    );
    if (!started) {
      deliverResultLater(session, failed("start-failed"));
    }
  }

  void Scanner::scanImage(const std::string& path, ResultCallback onResult) {
    stop();
    auto session = std::make_shared<ScanSession>();
    session->onResult = std::move(onResult);
    m_session = session;
    if (!helperInstalled()) {
      deliverResultLater(session, failed("no-helper"));
      return;
    }
    BlockingPool::instance().run(path, [session, path] {
      std::string error;
      std::optional<std::string> bytes = readPicture(path, error);
      DeferredCall::callLater([session, bytes = std::move(bytes), error = std::move(error)]() mutable {
        {
          const std::lock_guard lock(session->mutex);
          if (session->closed) {
            if (bytes.has_value()) {
              util::secureWipe(*bytes);
            }
            return;
          }
        }
        if (!bytes.has_value()) {
          deliverResult(session, failed(std::move(error)));
          return;
        }
        process::RunOptions options;
        options.cancel = session->cancel;
        options.timeout = kImageTimeout;
        options.maxOutputBytes = kMaxResultBytes;
        options.stdinData = std::move(*bytes);
        const bool started = process::runAsync(
            std::vector<std::string>{network_sign_in::kInspectHelper, "qr-image"},
            process::RunCallbacks{.onExit =
                                      [session](process::RunResult run) {
                                        Result result = resultFromImageRun(run);
                                        DeferredCall::callLater([session, result = std::move(result)]() mutable {
                                          deliverResult(session, std::move(result));
                                        });
                                      }},
            std::move(options)
        );
        if (!started) {
          deliverResult(session, failed("start-failed"));
        }
      });
    });
  }

} // namespace qr_scan
