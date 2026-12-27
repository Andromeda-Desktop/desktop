#include "dbus/speech/dbus_speech_client.h"

#include "core/deferred_call.h"
#include "core/log.h"
#include "util/string_utils.h"

#include <sdbus-c++/sdbus-c++.h>
#include <string_view>
#include <tuple>
#include <utility>

namespace {

  constexpr Logger kLog("speech");

  const sdbus::ServiceName kName{"org.andromeda.Speech1"};
  const sdbus::ObjectPath kPath{"/org/andromeda/Speech1"};
  constexpr auto kInterface = "org.andromeda.Speech1";

  SpeechClient::Error errorOf(const sdbus::Error& error) {
    const std::string_view name = error.getName();
    if (name == "org.andromeda.Speech1.Error.NoModel") {
      return SpeechClient::Error::NoModel;
    }
    if (name == "org.andromeda.Speech1.Error.TooLong") {
      return SpeechClient::Error::TooLong;
    }
    if (name == "org.andromeda.Speech1.Error.NoSource") {
      return SpeechClient::Error::NoSource;
    }
    for (const std::string_view gone : {
             "org.freedesktop.DBus.Error.ServiceUnknown", "org.freedesktop.DBus.Error.NameHasNoOwner",
             "org.freedesktop.DBus.Error.NoReply", "org.freedesktop.DBus.Error.Disconnected",
             "org.freedesktop.DBus.Error.Spawn.", "org.freedesktop.systemd1."
         }) {
      if (name.starts_with(gone)) {
        return SpeechClient::Error::Unavailable;
      }
    }
    return SpeechClient::Error::Failed;
  }

  SpeechClient::EndReason endReasonOf(std::string_view reason) {
    if (reason == "done") {
      return SpeechClient::EndReason::Done;
    }
    if (reason == "stopped") {
      return SpeechClient::EndReason::Stopped;
    }
    if (reason == "replaced") {
      return SpeechClient::EndReason::Replaced;
    }
    return reason == "no-source" ? SpeechClient::EndReason::NoSource : SpeechClient::EndReason::Failed;
  }

  using WireModel = sdbus::Struct<
      std::string, std::string, std::string, std::string, std::string, std::string, std::uint64_t, std::string,
      std::uint64_t>;

} // namespace

DbusSpeechClient::DbusSpeechClient(sdbus::IConnection& sessionBus) : m_bus(sessionBus) {}

DbusSpeechClient::~DbusSpeechClient() = default;

bool DbusSpeechClient::connect() {
  if (m_proxy != nullptr) {
    return true;
  }
  try {
    auto proxy = sdbus::createProxy(m_bus, kName, kPath);
    proxy->uponSignal("Sentence").onInterface(kInterface).call(
        [this](std::uint32_t id, std::uint32_t start, std::uint32_t end) {
          route(id, false, [start, end](Session& session) {
            if (session.sentence) {
              session.sentence(start, end);
            }
          });
        }
    );
    proxy->uponSignal("Word").onInterface(kInterface).call(
        [this](std::uint32_t id, std::uint32_t start, std::uint32_t end) {
          route(id, false, [start, end](Session& session) {
            if (session.word) {
              session.word(start, end);
            }
          });
        }
    );
    proxy->uponSignal("Heard").onInterface(kInterface).call(
        [this](std::uint32_t id, const std::string& text, bool final) {
          route(id, false, [text, final](Session& session) {
            if (session.heard) {
              session.heard(text, final);
            }
          });
        }
    );
    proxy->uponSignal("Level").onInterface(kInterface).call([this](std::uint32_t id, double level) {
      route(id, false, [level](Session& session) {
        if (session.level) {
          session.level(level);
        }
      });
    });
    proxy->uponSignal("Ended").onInterface(kInterface).call([this](std::uint32_t id, const std::string& reason) {
      route(id, true, [end = endReasonOf(reason)](Session& session) {
        if (session.ended) {
          session.ended(end);
        }
      });
    });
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
        m_bus, kName, [this](const std::string& /*name*/, const std::string& oldOwner, const std::string& /*newOwner*/) {
          if (oldOwner.empty()) {
            return;
          }
          endAll(EndReason::Unavailable);
          if (m_modelChanged) {
            const ModelChanged listener = m_modelChanged;
            listener({}, ModelState::Absent, 0, std::nullopt);
          }
        }
    );
    m_proxy = std::move(proxy);
  } catch (const sdbus::Error& error) {
    kLog.warn("speech service unreachable: {}", error.what());
    m_owner = {};
    return false;
  }
  return true;
}

void DbusSpeechClient::releaseWhenIdle() {
  const auto idle = [this] {
    return m_sessions.empty() && m_starting == 0 && m_calls == 0 && !m_modelChanged;
  };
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

void DbusSpeechClient::route(std::uint32_t id, bool last, std::function<void(Session&)> deliver) {
  const auto found = m_sessions.find(id);
  if (found == m_sessions.end()) {
    if (m_starting > 0) {
      m_early.push_back({.id = id, .deliver = std::move(deliver), .last = last});
    }
    return;
  }
  // A callback may stop the session it belongs to.
  Session session = found->second;
  if (last) {
    m_sessions.erase(found);
  }
  deliver(session);
  releaseWhenIdle();
}

void DbusSpeechClient::started(
    Session session, const Started& done, std::expected<std::uint32_t, Error> result
) {
  --m_starting;
  std::vector<Early> early;
  if (result.has_value()) {
    m_sessions.insert_or_assign(*result, std::move(session));
    std::vector<Early> others;
    for (Early& signal : m_early) {
      (signal.id == *result ? early : others).push_back(std::move(signal));
    }
    m_early = std::move(others);
  }
  if (m_starting == 0) {
    m_early.clear();
  }
  done(result);
  if (result.has_value()) {
    for (Early& signal : early) {
      route(*result, signal.last, std::move(signal.deliver));
    }
  }
  releaseWhenIdle();
}

void DbusSpeechClient::speak(
    std::string text, const std::string& voice, double rate, Session session, Started done
) {
  if (!connect()) {
    done(std::unexpected(Error::Unavailable));
    return;
  }
  ++m_starting;
  try {
    m_proxy->callMethodAsync("Speak")
        .onInterface(kInterface)
        .withArguments(text, voice, rate)
        .uponReplyInvoke([this, session, done](std::optional<sdbus::Error> error, std::uint32_t id) {
          if (error.has_value()) {
            kLog.info("Speak: {}", error->what());
            started(session, done, std::unexpected(errorOf(*error)));
          } else {
            started(session, done, id);
          }
        });
  } catch (const sdbus::Error& error) {
    kLog.warn("Speak: {}", error.what());
    started(std::move(session), done, std::unexpected(errorOf(error)));
  }
}

void DbusSpeechClient::listen(
    const std::string& source, const std::string& language, Session session, Started done
) {
  if (!connect()) {
    done(std::unexpected(Error::Unavailable));
    return;
  }
  ++m_starting;
  try {
    m_proxy->callMethodAsync("Listen")
        .onInterface(kInterface)
        .withArguments(source, language)
        .uponReplyInvoke([this, session, done](std::optional<sdbus::Error> error, std::uint32_t id) {
          if (error.has_value()) {
            kLog.info("Listen: {}", error->what());
            started(session, done, std::unexpected(errorOf(*error)));
          } else {
            started(session, done, id);
          }
        });
  } catch (const sdbus::Error& error) {
    kLog.warn("Listen: {}", error.what());
    started(std::move(session), done, std::unexpected(errorOf(error)));
  }
}

void DbusSpeechClient::send(const char* method, std::uint32_t id) {
  if (m_proxy == nullptr) {
    return;
  }
  try {
    m_proxy->callMethod(method).onInterface(kInterface).withArguments(id).dontExpectReply();
  } catch (const sdbus::Error& error) {
    kLog.warn("{}: {}", method, error.what());
  }
}

void DbusSpeechClient::pause(std::uint32_t id) { send("Pause", id); }

void DbusSpeechClient::resume(std::uint32_t id) { send("Resume", id); }

void DbusSpeechClient::skip(std::uint32_t id, std::int32_t sentences) {
  if (m_proxy == nullptr) {
    return;
  }
  try {
    m_proxy->callMethod("Skip").onInterface(kInterface).withArguments(id, sentences).dontExpectReply();
  } catch (const sdbus::Error& error) {
    kLog.warn("Skip: {}", error.what());
  }
}

void DbusSpeechClient::setRate(std::uint32_t id, double rate) {
  if (m_proxy == nullptr) {
    return;
  }
  try {
    m_proxy->callMethod("SetRate").onInterface(kInterface).withArguments(id, rate).dontExpectReply();
  } catch (const sdbus::Error& error) {
    kLog.warn("SetRate: {}", error.what());
  }
}

void DbusSpeechClient::stop(std::uint32_t id) {
  if (m_sessions.erase(id) == 0) {
    return;
  }
  send("Stop", id);
  releaseWhenIdle();
}

void DbusSpeechClient::endAll(EndReason reason) {
  const auto sessions = std::exchange(m_sessions, {});
  for (const auto& [id, session] : sessions) {
    if (session.ended) {
      session.ended(reason);
    }
  }
  releaseWhenIdle();
}

void DbusSpeechClient::models(Models done) {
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
          if (error.has_value()) {
            kLog.info("Models: {}", error->what());
            done(std::unexpected(errorOf(*error)));
          } else {
            std::vector<Model> models;
            models.reserve(wire.size());
            for (const WireModel& m : wire) {
              models.push_back(Model{
                  .name = std::get<0>(m),
                  .kind = std::get<1>(m),
                  .languages = StringUtils::splitWhitespace(std::get<2>(m)),
                  .title = std::get<3>(m),
                  .licence = std::get<4>(m),
                  .author = std::get<5>(m),
                  .size = std::get<6>(m),
                  .state = modelStateFromWire(std::get<7>(m)),
                  .loaded = std::get<8>(m),
              });
            }
            done(std::move(models));
          }
          releaseWhenIdle();
        });
  } catch (const sdbus::Error& error) {
    --m_calls;
    kLog.warn("Models: {}", error.what());
    done(std::unexpected(errorOf(error)));
    releaseWhenIdle();
  }
}

template <typename... Args>
void DbusSpeechClient::callModel(const char* method, std::function<void(std::optional<Error>)> done, Args... args) {
  if (!connect()) {
    done(Error::Unavailable);
    return;
  }
  ++m_calls;
  try {
    m_proxy->callMethodAsync(method)
        .onInterface(kInterface)
        .withArguments(args...)
        .uponReplyInvoke([this, method, done](std::optional<sdbus::Error> error) {
          --m_calls;
          if (error.has_value()) {
            kLog.warn("{}: {}", method, error->what());
            done(errorOf(*error));
          } else {
            done(std::nullopt);
          }
          releaseWhenIdle();
        });
  } catch (const sdbus::Error& error) {
    --m_calls;
    kLog.warn("{}: {}", method, error.what());
    done(errorOf(error));
    releaseWhenIdle();
  }
}

void DbusSpeechClient::download(const std::string& name, std::function<void(std::optional<Error>)> done) {
  callModel("Download", std::move(done), name);
}

void DbusSpeechClient::remove(const std::string& name, std::function<void(std::optional<Error>)> done) {
  callModel("Remove", std::move(done), name);
}

void DbusSpeechClient::setModelListener(ModelChanged listener) {
  m_modelChanged = std::move(listener);
  if (m_modelChanged) {
    (void)connect();
  } else {
    releaseWhenIdle();
  }
}
