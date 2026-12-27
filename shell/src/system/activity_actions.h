#pragma once

#include "core/requested.h"
#include "dbus/systemd/systemd_units_service.h"
#include "system/xdg_autostart.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>

class SystemBus;

namespace sdbus {
  class IConnection;
  class IProxy;
} // namespace sdbus

struct ActivityActionResult {
  bool ok = false;
  bool accessDenied = false; // polkit said no or the user cancelled: "You need administrator rights."
  // Disable only: a socket or D-Bus activation can still start the unit.
  bool stillStartsOnDemand = false;
  std::string error;
};

// Writes or removes the user's Hidden=true override for an autostart entry. An override the shell created carries
// X-Andromeda-Override=true and is deleted on undo; the user's own file only gains or loses its Hidden= line.
bool setAutostartHidden(const std::string& userDir, const AutostartEntry& entry, bool hidden, std::string& error);

// Stop and Disable at login for Activity rows. User units go to the user manager; system units go through
// polkit (org.freedesktop.systemd1.manage-units / manage-unit-files) with the shell's agent.
class ActivityActions {
public:
  using Reply = std::function<void(ActivityActionResult)>;

  // systemBus may be null: system-unit reads (on-demand check) then report false.
  ActivityActions(sdbus::IConnection& userBus, SystemBus* systemBus);
  ~ActivityActions();

  ActivityActions(const ActivityActions&) = delete;
  ActivityActions& operator=(const ActivityActions&) = delete;

  void stop(const SystemdUnit& unit, Reply reply);
  // SIGKILL to every process of the unit (KillUnit "all"): for an app that ignores Stop.
  void forceQuit(const SystemdUnit& unit, Reply reply);
  // Pause: FreezeUnit stops every process of the unit (cgroup freezer) until ThawUnit; memory stays allocated.
  void setFrozen(const SystemdUnit& unit, bool frozen, Reply reply);
  // Runtime CPUQuotaPerSecUSec and MemoryHigh (soft cap) until the unit restarts; kNoLimit removes a limit.
  static constexpr std::uint64_t kNoLimit = UINT64_MAX;
  struct Limits {
    std::uint64_t cpuQuotaPerSecUsec = kNoLimit;
    std::uint64_t memoryHighBytes = kNoLimit;
    bool operator==(const Limits&) const = default;
  };
  void setLimits(const SystemdUnit& unit, const Limits& wanted, Reply reply);
  // What a picker shows: the open request's limits, else `actual`, read from the unit's cgroup.
  [[nodiscard]] Limits limits(const std::string& unit, const Limits& actual) const;
  // The unit's cgroup was read: completes the request these limits answer.
  void observeLimits(const std::string& unit, const Limits& actual);
  // State, unit file state and cgroup of one unit by name; nullopt when its manager has not loaded it.
  void describeUnit(const std::string& name, bool systemManager, std::function<void(std::optional<SystemdUnit>)> reply);
  // An autostart unit (app-*@autostart.service) gets the XDG override in autostartUserDir; any other unit gets
  // DisableUnitFiles, which keeps the unit file and removes only its [Install] links.
  void disableAtLogin(const SystemdUnit& unit, const std::vector<AutostartEntry>& autostart, const std::string& autostartUserDir, Reply reply);
  // Undo of disableAtLogin.
  void enableAtLogin(const SystemdUnit& unit, const std::vector<AutostartEntry>& autostart, const std::string& autostartUserDir, Reply reply);

private:
  void sendLimits(const SystemdUnit& unit, const Limits& wanted, Reply reply);
  void checkOnDemand(const SystemdUnit& unit, ActivityActionResult result, Reply reply);
  sdbus::IProxy& proxyFor(const SystemdUnit& unit, const std::string& path);
  // setAutostartHidden on SharedWorker; `reply` runs on the main loop.
  void setAutostartHiddenAsync(
      const SystemdUnit& unit, const std::vector<AutostartEntry>& autostart, const std::string& autostartUserDir,
      bool hidden, Reply reply
  );

  sdbus::IConnection& m_userBus;
  SystemBus* m_interactiveBus;
  sdbus::IConnection* m_systemBus;
  std::map<std::string, std::unique_ptr<sdbus::IProxy>> m_proxies; // by "u:" or "s:" + object path
  std::map<std::string, Requested<Limits>> m_limits;               // by unit name
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
