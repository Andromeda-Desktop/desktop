#include "dbus/picture_text/dbus_picture_text_client.h"

#include "core/deferred_call.h"
#include "core/log.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <sdbus-c++/sdbus-c++.h>
#include <string_view>
#include <sys/mman.h>
#include <tuple>
#include <unistd.h>
#include <utility>

namespace picture_text {

  namespace {
    constexpr Logger kLog("picture-text");

    const sdbus::ServiceName kName{"org.andromeda.PictureText1"};
    const sdbus::ObjectPath kPath{"/org/andromeda/PictureText1"};
    constexpr auto kInterface = "org.andromeda.PictureText1";

    using WireQuad = sdbus::Struct<
        std::int32_t, std::int32_t, std::int32_t, std::int32_t, std::int32_t, std::int32_t, std::int32_t, std::int32_t>;
    // (line, block, corners) of Found, (start, end, corners) of a word.
    using WirePlace = sdbus::Struct<std::uint32_t, std::uint32_t, WireQuad>;
    using WireLine = sdbus::Struct<std::uint32_t, std::string, double, std::vector<WirePlace>>;
    using WireModel = sdbus::Struct<
        std::string, std::string, std::string, std::string, std::string, std::uint64_t, std::string, std::uint64_t>;

    bool gone(std::string_view name) {
      return std::ranges::any_of(
          std::initializer_list<std::string_view>{
              "org.freedesktop.DBus.Error.ServiceUnknown", "org.freedesktop.DBus.Error.NameHasNoOwner",
              "org.freedesktop.DBus.Error.NoReply", "org.freedesktop.DBus.Error.Disconnected",
              "org.freedesktop.DBus.Error.Spawn.", "org.freedesktop.systemd1."
          },
          [name](std::string_view prefix) { return name.starts_with(prefix); }
      );
    }

    Error errorOf(const sdbus::Error& error) {
      const std::string_view name = error.getName();
      if (name == "org.andromeda.PictureText1.Error.NotAllowed") {
        return Error::NotAllowed;
      }
      if (name == "org.andromeda.PictureText1.Error.Included") {
        return Error::Included;
      }
      return gone(name) ? Error::Unavailable : Error::Failed;
    }

    End refusalOf(const sdbus::Error& error) {
      const std::string_view name = error.getName();
      if (name == "org.andromeda.PictureText1.Error.TooLarge") {
        return End::TooLarge;
      }
      if (name == "org.andromeda.PictureText1.Error.BadPicture") {
        return End::BadPicture;
      }
      if (name == "org.andromeda.PictureText1.Error.Busy") {
        return End::Busy;
      }
      if (name == "org.andromeda.PictureText1.Error.NotAllowed") {
        return End::NotAllowed;
      }
      return gone(name) ? End::Unavailable : End::Failed;
    }

    End endOf(std::string_view reason) {
      if (reason == "done") {
        return End::Done;
      }
      return reason == "stopped" ? End::Stopped : End::Failed;
    }

    const char* formatName(PixelFormat format) {
      switch (format) {
      case PixelFormat::Bgrx:
        return "bgrx";
      case PixelFormat::Bgra:
        return "bgra";
      case PixelFormat::Rgba:
        return "rgba";
      case PixelFormat::Rgb:
        break;
      }
      return "rgb";
    }

    // A memfd holding the rows, sealed so the service can map it. -1 when the system refuses one.
    int sealed(std::span<const std::uint8_t> bytes) {
      const int fd = ::memfd_create("picture-text", MFD_CLOEXEC | MFD_ALLOW_SEALING);
      if (fd < 0) {
        return -1;
      }
      while (!bytes.empty()) {
        const ssize_t wrote = ::write(fd, bytes.data(), bytes.size());
        if (wrote < 0 && errno == EINTR) {
          continue;
        }
        if (wrote <= 0) {
          ::close(fd);
          return -1;
        }
        bytes = bytes.subspan(static_cast<std::size_t>(wrote));
      }
      if (::fcntl(fd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) != 0) {
        ::close(fd);
        return -1;
      }
      return fd;
    }

    Quad quadOf(const WireQuad& q) {
      const auto at = [](std::int32_t x, std::int32_t y) {
        return Point{static_cast<float>(x), static_cast<float>(y)};
      };
      return {at(std::get<0>(q), std::get<1>(q)), at(std::get<2>(q), std::get<3>(q)),
              at(std::get<4>(q), std::get<5>(q)), at(std::get<6>(q), std::get<7>(q))};
    }

    // Words whose offsets cut the text at characters, in the order of the text.
    std::vector<Word> wordsOf(const std::string& text, const std::vector<WirePlace>& wire) {
      const auto boundary = [&text](std::size_t at) {
        return at == text.size() || (static_cast<unsigned char>(text[at]) & 0xC0U) != 0x80U;
      };
      std::vector<Word> words;
      words.reserve(wire.size());
      for (const WirePlace& w : wire) {
        const std::uint32_t start = std::get<0>(w);
        const std::uint32_t end = std::get<1>(w);
        if (start < end && end <= text.size() && boundary(start) && boundary(end)) {
          words.push_back({.start = start, .end = end, .quad = quadOf(std::get<2>(w))});
        } else {
          kLog.warn("a word of {} to {} in a line of {} bytes", start, end, text.size());
        }
      }
      std::ranges::sort(words, {}, &Word::start);
      return words;
    }
  } // namespace

  DbusClient::DbusClient(sdbus::IConnection& sessionBus) : m_bus(sessionBus) {}

  DbusClient::~DbusClient() {
    for (const auto& [id, read] : m_reads) {
      if (read.service) {
        sendStop(*read.service);
      }
    }
  }

  bool DbusClient::connect() {
    if (m_proxy != nullptr) {
      return true;
    }
    try {
      auto proxy = sdbus::createProxy(m_bus, kName, kPath);
      proxy->uponSignal("Found").onInterface(kInterface).call(
          [this](std::uint32_t service, const std::vector<WirePlace>& wire) {
            std::vector<Line> lines;
            lines.reserve(wire.size());
            for (const WirePlace& place : wire) {
              lines.push_back({.number = std::get<0>(place), .block = std::get<1>(place),
                               .quad = quadOf(std::get<2>(place)), .text = {}, .words = {}, .confidence = 0.0});
            }
            route(service, [this, lines = std::move(lines)](ReadId id) { found(id, lines); });
          }
      );
      proxy->uponSignal("Lines").onInterface(kInterface).call(
          [this](std::uint32_t service, const std::vector<WireLine>& wire) {
            std::vector<Line> lines;
            lines.reserve(wire.size());
            for (const WireLine& l : wire) {
              const std::string& text = std::get<1>(l);
              lines.push_back({.number = std::get<0>(l), .block = 0, .quad = {}, .text = text,
                               .words = wordsOf(text, std::get<3>(l)), .confidence = std::get<2>(l)});
            }
            route(service, [this, lines = std::move(lines)](ReadId id) { fill(id, lines); });
          }
      );
      proxy->uponSignal("Ended").onInterface(kInterface).call(
          [this](std::uint32_t service, const std::string& reason, const std::vector<std::string>& missing) {
            route(service, [this, how = endOf(reason), missing](ReadId id) { end(id, how, missing); });
          }
      );
      proxy->uponSignal("ModelChanged")
          .onInterface(kInterface)
          .call([this](
                    const std::string& name, const std::string& state, std::uint64_t loaded, const std::string& reason
                ) {
            if (m_modelChanged) {
              const ModelChanged listener = m_modelChanged;
              listener(name, modelStateFromWire(state), loaded, modelFailureFromWire(reason));
            }
          });
      m_owner = NameOwnerWatch::changes(
          m_bus, kName,
          [this](const std::string& /*name*/, const std::string& oldOwner, const std::string& /*newOwner*/) {
            if (!oldOwner.empty()) {
              endAll();
            }
          }
      );
      m_proxy = std::move(proxy);
    } catch (const sdbus::Error& error) {
      kLog.warn("picture text service unreachable: {}", error.what());
      m_owner = {};
      return false;
    }
    return true;
  }

  void DbusClient::releaseWhenIdle() {
    const auto idle = [this] { return m_reads.empty() && m_starting == 0 && m_calls == 0 && !m_modelChanged; };
    if (m_proxy == nullptr || !idle()) {
      return;
    }
    DeferredCall::callLaterIfAlive(m_alive, [this, idle] {
      if (idle()) {
        m_owner = {};
        m_proxy.reset();
        m_early.clear();
      }
    });
  }

  Client::ReadId DbusClient::read(const Picture& picture, const std::vector<std::string>& scripts, Reading reading) {
    const ReadId id = ++m_last;
    m_reads.emplace(id, Read{.service = {}, .focus = {}, .reading = std::move(reading), .lines = {}});
    // Never inside read(): the caller does not know the id yet.
    const auto fail = [this, id](End how) {
      DeferredCall::callLaterIfAlive(m_alive, [this, id, how] { end(id, how, {}); });
    };
    const std::uint64_t size = std::uint64_t{picture.stride} * picture.height;
    if (size == 0 || size > picture.pixels.size()) {
      fail(End::BadPicture);
      return id;
    }
    const int fd = sealed(picture.pixels.first(static_cast<std::size_t>(size)));
    if (fd < 0) {
      kLog.warn("no memfd for a picture of {} bytes", size);
      fail(End::Failed);
      return id;
    }
    const sdbus::UnixFd pixels{fd, sdbus::adopt_fd};
    if (!connect()) {
      fail(End::Unavailable);
      return id;
    }
    ++m_starting;
    try {
      m_proxy->callMethodAsync("Read")
          .onInterface(kInterface)
          .withArguments(
              pixels, picture.width, picture.height, picture.stride, std::string(formatName(picture.format)), scripts
          )
          .uponReplyInvoke([this, id](std::optional<sdbus::Error> error, std::uint32_t service) {
            if (error.has_value()) {
              kLog.info("Read: {}", error->what());
              replied(id, std::unexpected(refusalOf(*error)));
            } else {
              replied(id, service);
            }
          });
    } catch (const sdbus::Error& error) {
      kLog.warn("Read: {}", error.what());
      --m_starting;
      fail(refusalOf(error));
    }
    return id;
  }

  void DbusClient::replied(ReadId id, std::expected<std::uint32_t, End> result) {
    --m_starting;
    std::vector<Early> early;
    if (result.has_value()) {
      std::vector<Early> others;
      for (Early& signal : m_early) {
        (signal.service == *result ? early : others).push_back(std::move(signal));
      }
      m_early = std::move(others);
    }
    if (m_starting == 0) {
      m_early.clear();
    }
    const std::weak_ptr<bool> alive = m_alive;
    const auto read = m_reads.find(id);
    if (read == m_reads.end()) {
      if (result.has_value()) {
        sendStop(*result);
      }
    } else if (!result.has_value()) {
      end(id, result.error(), {});
    } else {
      read->second.service = *result;
      if (read->second.focus) {
        sendFocus(*result, *read->second.focus);
      }
      if (read->second.finish) {
        sendStop(*result);
      }
      for (const Early& signal : early) {
        if (alive.expired()) {
          return;
        }
        signal.deliver(id);
      }
    }
    if (!alive.expired()) {
      releaseWhenIdle();
    }
  }

  void DbusClient::route(std::uint32_t service, std::function<void(ReadId)> deliver) {
    const auto read =
        std::ranges::find_if(m_reads, [service](const auto& entry) { return entry.second.service == service; });
    if (read != m_reads.end()) {
      deliver(read->first);
    } else if (m_starting > 0) {
      m_early.push_back({.service = service, .deliver = std::move(deliver)});
    }
  }

  void DbusClient::found(ReadId id, std::vector<Line> lines) {
    const auto read = m_reads.find(id);
    if (read == m_reads.end()) {
      return;
    }
    std::ranges::sort(lines, {}, &Line::number);
    read->second.lines = std::move(lines);
    changed(read->second);
  }

  void DbusClient::fill(ReadId id, std::vector<Line> lines) {
    const auto read = m_reads.find(id);
    if (read == m_reads.end()) {
      return;
    }
    for (Line& line : lines) {
      const auto place = std::ranges::lower_bound(read->second.lines, line.number, {}, &Line::number);
      if (place == read->second.lines.end() || place->number != line.number) {
        kLog.warn("line {} was never found", line.number);
        continue;
      }
      place->text = std::move(line.text);
      place->words = std::move(line.words);
      place->confidence = line.confidence;
      place->read = true;
    }
    changed(read->second);
  }

  void DbusClient::changed(const Read& read) {
    // Copies: the callback may stop the read.
    const auto callback = read.reading.lines;
    if (callback) {
      const std::vector<Line> lines = read.lines;
      callback(lines);
    }
  }

  void DbusClient::end(ReadId id, End how, const std::vector<std::string>& missing) {
    const auto read = m_reads.extract(id);
    if (read.empty()) {
      return;
    }
    const std::weak_ptr<bool> alive = m_alive;
    if (read.mapped().reading.ended) {
      read.mapped().reading.ended(how, missing);
    }
    if (!alive.expired()) {
      releaseWhenIdle();
    }
  }

  void DbusClient::endAll() {
    // A read without its reply yet hears from the call itself.
    std::vector<ReadId> ids;
    for (const auto& [id, read] : m_reads) {
      if (read.service) {
        ids.push_back(id);
      }
    }
    const std::weak_ptr<bool> alive = m_alive;
    for (const ReadId id : ids) {
      end(id, End::Unavailable, {});
      if (alive.expired()) {
        return;
      }
    }
    if (m_modelChanged) {
      const ModelChanged listener = m_modelChanged;
      listener({}, ModelState::Absent, 0, std::nullopt);
    }
  }

  void DbusClient::sendFocus(std::uint32_t service, const Area& area) {
    try {
      m_proxy->callMethod("Focus")
          .onInterface(kInterface)
          .withArguments(service, area.x, area.y, area.width, area.height)
          .dontExpectReply();
    } catch (const sdbus::Error& error) {
      kLog.warn("Focus: {}", error.what());
    }
  }

  void DbusClient::sendStop(std::uint32_t service) {
    try {
      m_proxy->callMethod("Stop").onInterface(kInterface).withArguments(service).dontExpectReply();
    } catch (const sdbus::Error& error) {
      kLog.warn("Stop: {}", error.what());
    }
  }

  void DbusClient::focus(ReadId id, const Area& area) {
    const auto read = m_reads.find(id);
    if (read == m_reads.end()) {
      return;
    }
    if (read->second.service) {
      sendFocus(*read->second.service, area);
    } else {
      read->second.focus = area;
    }
  }

  void DbusClient::stop(ReadId id) {
    const auto read = m_reads.extract(id);
    if (read.empty()) {
      return;
    }
    // Without a reply yet, replied() sends the Stop.
    if (read.mapped().service) {
      sendStop(*read.mapped().service);
    }
    releaseWhenIdle();
  }

  void DbusClient::finish(ReadId id) {
    const auto read = m_reads.find(id);
    if (read == m_reads.end()) {
      return;
    }
    if (read->second.service) {
      sendStop(*read->second.service);
    } else {
      read->second.finish = true;
    }
  }

  void DbusClient::models(Models done) {
    if (!connect()) {
      done(std::unexpected(Error::Unavailable));
      return;
    }
    ++m_calls;
    try {
      m_proxy->callMethodAsync("Models")
          .onInterface(kInterface)
          .uponReplyInvoke([this, done](std::optional<sdbus::Error> error, std::vector<WireModel> wire) {
            --m_calls;
            releaseWhenIdle();
            if (error.has_value()) {
              kLog.info("Models: {}", error->what());
              done(std::unexpected(errorOf(*error)));
              return;
            }
            std::vector<Model> models;
            models.reserve(wire.size());
            for (const WireModel& m : wire) {
              models.push_back(Model{
                  .name = std::get<0>(m),
                  .scripts = StringUtils::splitWhitespace(std::get<1>(m)),
                  .title = std::get<2>(m),
                  .licence = std::get<3>(m),
                  .author = std::get<4>(m),
                  .size = std::get<5>(m),
                  .state = modelStateFromWire(std::get<6>(m)),
                  .loaded = std::get<7>(m),
              });
            }
            done(std::move(models));
          });
    } catch (const sdbus::Error& error) {
      --m_calls;
      kLog.warn("Models: {}", error.what());
      releaseWhenIdle();
      done(std::unexpected(errorOf(error)));
    }
  }

  void DbusClient::callModel(
      const char* method, const std::string& name, std::function<void(std::optional<Error>)> done
  ) {
    if (!connect()) {
      done(Error::Unavailable);
      return;
    }
    ++m_calls;
    try {
      m_proxy->callMethodAsync(method)
          .onInterface(kInterface)
          .withArguments(name)
          .uponReplyInvoke([this, method, done](std::optional<sdbus::Error> error) {
            --m_calls;
            releaseWhenIdle();
            if (error.has_value()) {
              kLog.warn("{}: {}", method, error->what());
              done(errorOf(*error));
            } else {
              done(std::nullopt);
            }
          });
    } catch (const sdbus::Error& error) {
      --m_calls;
      kLog.warn("{}: {}", method, error.what());
      releaseWhenIdle();
      done(errorOf(error));
    }
  }

  void DbusClient::download(const std::string& name, std::function<void(std::optional<Error>)> done) {
    callModel("Download", name, std::move(done));
  }

  void DbusClient::remove(const std::string& name, std::function<void(std::optional<Error>)> done) {
    callModel("Remove", name, std::move(done));
  }

  void DbusClient::setModelListener(ModelChanged listener) {
    m_modelChanged = std::move(listener);
    if (m_modelChanged) {
      (void)connect();
    } else {
      releaseWhenIdle();
    }
  }

} // namespace picture_text
