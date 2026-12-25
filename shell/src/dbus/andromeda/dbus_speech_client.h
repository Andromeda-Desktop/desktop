#pragma once

#include "dbus/andromeda/speech_client.h"
#include "dbus/name_owner_watch.h"

#include <map>
#include <memory>

namespace sdbus {
  class IConnection;
  class IProxy;
} // namespace sdbus

// SpeechClient over the session bus. Nothing is on the bus until the first call, and again once no session, call or
// model listener needs it.
class DbusSpeechClient final : public SpeechClient {
public:
  explicit DbusSpeechClient(sdbus::IConnection& sessionBus);
  ~DbusSpeechClient() override;
  DbusSpeechClient(const DbusSpeechClient&) = delete;
  DbusSpeechClient& operator=(const DbusSpeechClient&) = delete;

  void speak(std::string text, const std::string& voice, double rate, Session session, Started started) override;
  void listen(const std::string& source, const std::string& language, Session session, Started started) override;
  void pause(std::uint32_t id) override;
  void resume(std::uint32_t id) override;
  void skip(std::uint32_t id, std::int32_t sentences) override;
  void setRate(std::uint32_t id, double rate) override;
  void stop(std::uint32_t id) override;
  void models(Models done) override;
  void download(const std::string& name, std::function<void(std::optional<Error>)> done) override;
  void remove(const std::string& name, std::function<void(std::optional<Error>)> done) override;
  void setModelListener(ModelChanged listener) override;

  [[nodiscard]] bool connected() const noexcept { return m_proxy != nullptr; }

private:
  // A signal that came before the reply naming its session.
  struct Early {
    std::uint32_t id = 0;
    std::function<void(Session&)> deliver;
    bool last = false;
  };

  bool connect();
  // Drops the proxy and the name watch from the next loop turn when nothing needs them.
  void releaseWhenIdle();
  void started(Session session, const Started& done, std::expected<std::uint32_t, Error> result);
  void route(std::uint32_t id, bool last, std::function<void(Session&)> deliver);
  void endAll(EndReason reason);
  void send(const char* method, std::uint32_t id);
  template <typename... Args> void callModel(const char* method, std::function<void(std::optional<Error>)> done, Args... args);

  sdbus::IConnection& m_bus;
  std::unique_ptr<sdbus::IProxy> m_proxy;
  NameOwnerWatch m_owner;
  std::map<std::uint32_t, Session> m_sessions;
  std::vector<Early> m_early;
  ModelChanged m_modelChanged;
  int m_starting = 0;
  int m_calls = 0;
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
