#pragma once

#include "app/service_host.h"
#include "dbus/name_owner_watch.h"
#include "session/session_guard.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

class AwayCameras;
class AwayWatch;
class IpcService;
class LogindService;
class PeopleService;
class PowerConfigService;
class SessionBus;
class SystemBus;

namespace sdbus {
  class IProxy;
}

// This user's session among the others: logind and the power configuration, what stands in the way of ending the
// session, and who else is at the computer. Start needs the system bus; without logind or without the people service
// those stay null. The session guard exists from construction.
class SessionModule final : public ServiceModule {
public:
  struct Hooks {
    // logind's block inhibitors changed; also once when System1 is first asked.
    std::function<void()> inhibitorsChanged;
    // Both run once logind is there, before and after the session guard starts. A throw drops the logind service.
    std::function<void(LogindService&, PowerConfigService&)> powerStarted;
    std::function<void(LogindService&)> logindStarted;
    std::function<void(bool away)> away;
    std::function<void(PeopleService&)> peopleStarted;
  };

  SessionModule(
      const std::unique_ptr<SystemBus>& systemBus, const std::unique_ptr<SessionBus>& sessionBus, IpcService& ipc,
      Hooks hooks
  );
  ~SessionModule() override;

  [[nodiscard]] std::string_view name() const override { return "session"; }
  void start(const Config& config) override;

  [[nodiscard]] LogindService* logind() const noexcept { return m_logind.get(); }
  [[nodiscard]] PowerConfigService* powerConfig() const noexcept { return m_powerConfig.get(); }
  [[nodiscard]] sdbus::IProxy* system1Login() const noexcept { return m_system1Login.get(); }
  [[nodiscard]] SessionGuard& guard() noexcept { return m_guard; }
  [[nodiscard]] PeopleService* people() const noexcept { return m_people.get(); }
  // Somebody else is at the screen.
  [[nodiscard]] bool away() const noexcept;
  // Stops or gives back the cameras of this user's apps; nothing without a session bus.
  void setCamerasAway(bool away, std::vector<std::uint32_t> clients);

private:
  void startLogind();
  void startPeople();

  const std::unique_ptr<SystemBus>& m_systemBus;
  const std::unique_ptr<SessionBus>& m_sessionBus;
  IpcService& m_ipc;
  Hooks m_hooks;
  std::unique_ptr<sdbus::IProxy> m_system1Login;
  NameOwnerWatch m_system1Watch;
  std::unique_ptr<AwayWatch> m_awayWatch;
  std::unique_ptr<AwayCameras> m_awayCameras;
  std::unique_ptr<PeopleService> m_people;
  std::unique_ptr<LogindService> m_logind;
  std::unique_ptr<PowerConfigService> m_powerConfig;
  SessionGuard m_guard;
};
