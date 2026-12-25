#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "protocols/ipc_channel.h"

class SystemBus;

namespace sdbus {
  class IProxy;
  class ObjectPath;
}

class LogindService {
public:
  using SessionLockCallback = std::function<void()>;
  using IdleInhibitCallback = std::function<void()>;
  // Gets the lock fd (CLOEXEC; closing it releases the lock), or an empty Fd when logind refused.
  using InhibitCallback = std::function<void(ipc::Fd)>;

  static constexpr std::string_view kBusName = "org.freedesktop.login1";

  explicit LogindService(SystemBus& bus);
  ~LogindService();

  void setLockCallback(SessionLockCallback callback);
  void setUnlockCallback(SessionLockCallback callback);

  // Switched off while the session is locked, the integration stays until the unlock: loginctl can still unlock, and
  // the locked hint is cleared.
  void setSessionLockIntegrationEnabled(bool enabled);
  void setSessionLockedHint(bool locked);

  // Idle & lid-switch inhibits are async: logind can hang (ACPI), so the main thread never waits for them.
  // The callback runs on the main thread when a request reaches Held.
  enum class IdleInhibit : std::uint8_t { None, Pending, PendingCancelled, Held };
  [[nodiscard]] bool supportsIdleInhibit() const noexcept;
  [[nodiscard]] bool hasIdleInhibit() const noexcept { return m_idleHold.state == IdleInhibit::Held; }
  void setIdleInhibitCallback(IdleInhibitCallback callback);
  void acquireIdleInhibit();
  void releaseIdleInhibit();

  [[nodiscard]] bool supportsLidInhibit() const noexcept;
  [[nodiscard]] bool hasLidInhibit() const noexcept { return m_lidHold.state == IdleInhibit::Held; }
  void setLidInhibitCallback(IdleInhibitCallback callback);
  void acquireLidInhibit();
  void releaseLidInhibit();

  // The one owner of logind Inhibit (mode "block" or "delay"). Direct, not through System1: logind applies a lock
  // to its caller's session. Async: logind can hang. The callback never runs after this service is gone; a caller
  // that can die first checks its own lifetime.
  void inhibit(std::string what, std::string who, std::string why, std::string mode, InhibitCallback callback);

  // Whether the computer is shutting down or restarting now; false when logind does not say. Answers on the main thread,
  // never after this service is gone.
  void shuttingDown(std::function<void(bool)> callback);

private:
  struct InhibitHold {
    const char* what;
    const char* who;
    const char* why;
    IdleInhibit state = IdleInhibit::None;
    // Valid only in IdleInhibit::Held.
    int fd = -1;
    IdleInhibitCallback callback;
  };

  void ensureSessionLockMonitor();
  void syncSessionLockIntegration();
  void sendSessionLockedHint(bool locked);
  void attachSessionProxy(const sdbus::ObjectPath& sessionPath);
  void acquireHold(InhibitHold& hold);
  void releaseHold(InhibitHold& hold);

  SystemBus& m_bus;
  std::unique_ptr<sdbus::IProxy> m_managerProxy;
  std::unique_ptr<sdbus::IProxy> m_sessionProxy;
  bool m_sessionLockIntegrationWanted = false;
  bool m_sessionLocked = false;
  bool m_sessionLockIntegrationEnabled = false; // wanted or locked
  bool m_sessionResolving = false;
  std::optional<bool> m_pendingLockedHint;
  std::shared_ptr<int> m_aliveToken = std::make_shared<int>(0);
  SessionLockCallback m_lockCallback;
  SessionLockCallback m_unlockCallback;
  InhibitHold m_idleHold{.what = "idle", .who = "Andromeda", .why = "Caffeine"};
  InhibitHold m_lidHold{.what = "handle-lid-switch", .who = "Andromeda", .why = "Keep running when lid is closed"};
};
