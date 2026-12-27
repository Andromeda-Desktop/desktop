#include "compositors/andromeda/andromeda_runtime.h"

#include "compositors/andromeda/andromeda_event_handler.h"
#include "core/log.h"
#include "protocols/ipc_channel.h"
#include "protocols/xdg_dirs.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iterator>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <utility>

namespace compositors::andromeda {

  namespace {

    constexpr Logger kLog("andromeda_runtime");
    constexpr auto kRequestTimeout = std::chrono::milliseconds(500);
    constexpr std::size_t kReadBufferMaxBytes = 1024U * 1024U;
    constexpr std::string_view kSlideFamily = "workspace_slide";
    // A request of its own: a compositor that predates workspace_slide rejects only this one.
    constexpr std::string_view kSlideStreamRequest = R"({"cmd":"subscribe","events":["workspace_slide"]})";
    constexpr std::string_view kSlideStreamUnknown = "unknown subscription event: workspace_slide";
    constexpr std::string_view kSubscribeError = "unknown subscription event: ";

    [[nodiscard]] bool isSocketPath(const std::string& path) {
      struct stat st{};
      return !path.empty() && ::stat(path.c_str(), &st) == 0 && S_ISSOCK(st.st_mode);
    }

  } // namespace

  struct AndromedaRuntime::IpcReply {
    std::optional<nlohmann::json> json;
  };

  bool AndromedaRuntime::available() const {
    ensureResolved();
    return !m_socketPath.empty();
  }

  const std::string& AndromedaRuntime::socketPath() const {
    ensureResolved();
    return m_socketPath;
  }

  std::optional<nlohmann::json>
  AndromedaRuntime::commandReply(std::string_view cmd, std::optional<std::string_view> arg) const {
    nlohmann::json request = nlohmann::json::object();
    request["cmd"] = cmd;
    if (arg.has_value()) {
      request["arg"] = *arg;
    }
    auto payload = request.dump();
    payload.push_back('\n');

    const auto reply = this->request(payload);
    if (!reply.json.has_value() || !reply.json->is_object()) {
      return std::nullopt;
    }
    return reply.json;
  }

  std::optional<nlohmann::json>
  AndromedaRuntime::requestCommand(std::string_view cmd, std::optional<std::string_view> arg) const {
    auto reply = commandReply(cmd, arg);
    if (!reply.has_value() || reply->contains("err") || !reply->contains("ok")) {
      return std::nullopt;
    }
    return reply;
  }

  std::expected<nlohmann::json, std::string>
  AndromedaRuntime::commandResult(std::string_view cmd, std::optional<std::string_view> arg) const {
    auto reply = commandReply(cmd, arg);
    if (!reply.has_value()) {
      return std::unexpected(std::string{});
    }
    if (const auto err = reply->find("err"); err != reply->end()) {
      return std::unexpected(err->is_string() ? err->get<std::string>() : std::string{});
    }
    if (const auto ok = reply->find("ok"); ok != reply->end()) {
      return std::move(*ok);
    }
    return std::unexpected(std::string{});
  }

  bool AndromedaRuntime::requestAction(std::string_view action) const {
    return requestCommand("msg", action).has_value();
  }

  AndromedaRuntime::IpcReply AndromedaRuntime::request(std::string_view payload) const {
    ensureResolved();
    if (m_socketPath.empty() || payload.empty()) {
      return {};
    }
    const auto reply = ipc::request(m_socketPath, payload, ipc::EndOfRequest::KeepOpen, kReadBufferMaxBytes,
                                    std::chrono::steady_clock::now() + kRequestTimeout);
    if (reply.status != ipc::Status::Ok) {
      return {};
    }
    const std::string_view line = std::string_view(reply.data).substr(0, reply.data.find('\n'));
    if (line.empty()) {
      return {};
    }
    try {
      return {std::make_optional(nlohmann::json::parse(line))};
    } catch (const nlohmann::json::exception&) {
      return {};
    }
  }

  void AndromedaRuntime::refresh() {
    m_socketPath.clear();
    m_resolved = false;
    resolveSocketPath();
  }

  AndromedaRuntime::~AndromedaRuntime() { closeSocket(false); }

  void AndromedaRuntime::cleanup() {
    closeSocket(false);
    m_readBuffer.clear();
    m_reconnectBackoff.reset();
    notifyStreamReset();
  }

  std::vector<std::string_view> AndromedaRuntime::newFamilies(const AndromedaEventHandler* added) const {
    std::vector<std::string_view> wanted;
    const auto collect = [&wanted](const AndromedaEventHandler& handler) {
      for (const auto family : handler.families()) {
        if (!std::ranges::contains(wanted, family)) {
          wanted.push_back(family);
        }
      }
    };
    if (added == nullptr) {
      for (const auto* handler : m_eventHandlers) {
        collect(*handler);
      }
      return wanted;
    }
    std::vector<std::string_view> known;
    for (const auto* handler : m_eventHandlers) {
      known.insert(known.end(), handler->families().begin(), handler->families().end());
    }
    collect(*added);
    std::erase_if(wanted, [&known](std::string_view family) { return std::ranges::contains(known, family); });
    return wanted;
  }

  std::string AndromedaRuntime::subscribeRequests(const std::vector<std::string_view>& families) {
    auto plain = families;
    const auto wantsSlide = std::erase(plain, kSlideFamily) > 0;
    std::string requests;
    if (!plain.empty()) {
      requests = nlohmann::json{{"cmd", "subscribe"}, {"events", plain}}.dump();
      requests.push_back('\n');
    }
    if (wantsSlide) {
      requests.append(kSlideStreamRequest);
      requests.push_back('\n');
    }
    return requests;
  }

  void AndromedaRuntime::registerEventHandler(AndromedaEventHandler* handler) {
    if (handler == nullptr || std::ranges::contains(m_eventHandlers, handler)) {
      return;
    }
    const auto fresh = newFamilies(handler);
    m_eventHandlers.push_back(handler);
    if (m_eventSocketFd >= 0) {
      if (!ipc::writeAll(m_eventSocketFd, subscribeRequests(fresh), std::chrono::steady_clock::now() + kRequestTimeout)) {
        closeSocket(true);
      }
    } else if (available()) {
      connectIfNeeded();
    }
  }

  void AndromedaRuntime::unregisterEventHandler(AndromedaEventHandler* handler) {
    std::erase(m_eventHandlers, handler);
  }

  void AndromedaRuntime::dispatchEvent(std::string_view event, const nlohmann::json& data) const {
    for (auto* handler : m_eventHandlers) {
      if (handler != nullptr) {
        handler->handleEvent(event, data);
      }
    }
  }

  void AndromedaRuntime::notifyStreamReset() const {
    for (auto* handler : m_eventHandlers) {
      if (handler != nullptr) {
        handler->handleStreamReset();
      }
    }
  }

  int AndromedaRuntime::pollTimeoutMs() const noexcept {
    if (m_eventSocketFd >= 0 || !available()) {
      return -1;
    }
    if (m_nextReconnectAt.time_since_epoch().count() == 0) {
      return 0;
    }
    const auto remaining =
        std::chrono::ceil<std::chrono::milliseconds>(m_nextReconnectAt - std::chrono::steady_clock::now()).count();
    return static_cast<int>(std::max<std::int64_t>(0, remaining));
  }

  void AndromedaRuntime::dispatchPoll(short revents) {
    if (!available()) {
      return;
    }
    if (m_eventSocketFd < 0) {
      connectIfNeeded();
      return;
    }
    if ((revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
      closeSocket(true);
      return;
    }
    if ((revents & POLLIN) != 0) {
      readSocket();
    }
  }

  bool AndromedaRuntime::sendStreamCommand(std::string_view cmd, StreamReply done) {
    if (m_eventSocketFd < 0) {
      return false;
    }
    std::string line = nlohmann::json{{"cmd", cmd}}.dump();
    line.push_back('\n');
    if (!ipc::writeAll(m_eventSocketFd, line, std::chrono::steady_clock::now() + kRequestTimeout)) {
      closeSocket(true);
      return false;
    }
    m_waitingReplies.push_back(std::move(done));
    return true;
  }

  void AndromedaRuntime::connectIfNeeded() {
    ensureResolved();
    if (m_eventSocketFd >= 0 || m_socketPath.empty()) {
      return;
    }

    const auto now = std::chrono::steady_clock::now();
    if (m_nextReconnectAt.time_since_epoch().count() != 0 && now < m_nextReconnectAt) {
      return;
    }

    const auto deadline = now + kRequestTimeout;
    ipc::Fd fd = ipc::connectTo(m_socketPath, deadline, SOCK_STREAM | SOCK_NONBLOCK);
    if (!fd || !ipc::writeAll(fd.get(), subscribeRequests(newFamilies(nullptr)), deadline)) {
      scheduleReconnect();
      return;
    }

    m_eventSocketFd = fd.release();
    m_nextReconnectAt = {};
    m_reconnectBackoff.reset();
    m_readBuffer.clear();
    kLog.debug("connected to andromeda event stream");
  }

  void AndromedaRuntime::closeSocket(bool scheduleReconnectFlag) {
    if (m_eventSocketFd >= 0) {
      ::close(m_eventSocketFd);
      m_eventSocketFd = -1;
      notifyStreamReset();
      for (const auto& done : std::exchange(m_waitingReplies, {})) {
        done(std::nullopt);
      }
    }

    if (scheduleReconnectFlag) {
      scheduleReconnect();
    } else {
      m_nextReconnectAt = {};
    }
  }

  void AndromedaRuntime::scheduleReconnect() {
    const auto now = std::chrono::steady_clock::now();
    m_nextReconnectAt = now + m_reconnectBackoff.nextDelay();
  }

  void AndromedaRuntime::readSocket() {
    std::array<char, 4096> buffer{};
    while (true) {
      const ssize_t readBytes = ::read(m_eventSocketFd, buffer.data(), buffer.size());
      if (readBytes > 0) {
        m_readBuffer.insert(m_readBuffer.end(), buffer.begin(), buffer.begin() + readBytes);
        if (m_readBuffer.size() > kReadBufferMaxBytes) {
          kLog.warn("andromeda event stream read buffer exceeded {} bytes; reconnecting", kReadBufferMaxBytes);
          closeSocket(true);
          m_readBuffer.clear();
          return;
        }
        continue;
      }

      if (readBytes == 0) {
        closeSocket(true);
        return;
      }

      if (errno == EINTR) {
        continue;
      }
      if (errno == EAGAIN || errno == EWOULDBLOCK) {
        break;
      }

      closeSocket(true);
      return;
    }

    parseMessages();
  }

  void AndromedaRuntime::parseMessages() {
    auto lineStart = m_readBuffer.begin();
    for (auto it = m_readBuffer.begin(); it != m_readBuffer.end(); ++it) {
      if (*it != '\n') {
        continue;
      }

      std::string line(lineStart, it);
      if (!line.empty() && line.back() == '\r') {
        line.pop_back();
      }

      // A handler's own command can find the stream broken and close it.
      if (!line.empty() && (!handleMessage(line) || m_eventSocketFd < 0)) {
        m_readBuffer.clear();
        return;
      }

      lineStart = std::next(it);
    }

    if (lineStart != m_readBuffer.begin()) {
      m_readBuffer.erase(m_readBuffer.begin(), lineStart);
    }
  }

  bool AndromedaRuntime::handleMessage(std::string_view line) {
    nlohmann::json json;
    try {
      json = nlohmann::json::parse(line);
    } catch (const nlohmann::json::exception& e) {
      kLog.warn("failed to parse andromeda event stream message: {}", e.what());
      return true;
    }

    if (!json.is_object()) {
      return true;
    }

    if (const auto eventIt = json.find("event"); eventIt != json.end()) {
      if (eventIt->is_string()) {
        dispatchEvent(eventIt->get_ref<const std::string&>(), json.value("data", nlohmann::json()));
      }
      return true;
    }

    const auto err = json.find("err");
    const std::string_view errText = err != json.end() && err->is_string()
        ? std::string_view(err->get_ref<const std::string&>())
        : std::string_view{};
    if (errText == kSlideStreamUnknown) {
      if (!std::exchange(m_slideStreamUnsupportedLogged, true)) {
        kLog.info("compositor has no workspace_slide event; the bar's workspace capsule keeps its own springs");
      }
      return true;
    }
    // A subscribe line answers with events or with its own error: any other line answers the oldest command.
    if (!m_waitingReplies.empty() && !errText.starts_with(kSubscribeError)) {
      const StreamReply done = std::move(m_waitingReplies.front());
      m_waitingReplies.pop_front();
      done(std::move(json));
      return true;
    }
    if (err != json.end()) {
      kLog.warn("andromeda event stream returned an error, reconnecting");
      closeSocket(true);
      return false;
    }
    return true;
  }

  void AndromedaRuntime::ensureResolved() const {
    if (!m_resolved) {
      resolveSocketPath();
    }
  }

  void AndromedaRuntime::resolveSocketPath() const {
    m_resolved = true;
    m_socketPath = environmentSocketPath();
  }

  std::string AndromedaRuntime::environmentSocketPath() {
    if (const char* socketPath = std::getenv("ANDROMEDA_SOCKET"); socketPath != nullptr && socketPath[0] != '\0') {
      return socketPath;
    }

    const std::string runtimeDir = xdg::runtimeDir();
    const char* waylandDisplay = std::getenv("WAYLAND_DISPLAY");
    if (runtimeDir.empty() || waylandDisplay == nullptr || waylandDisplay[0] == '\0') {
      return {};
    }

    std::string fallback = runtimeDir + "/andromeda-" + waylandDisplay + ".sock";
    return isSocketPath(fallback) ? fallback : std::string();
  }

} // namespace compositors::andromeda
