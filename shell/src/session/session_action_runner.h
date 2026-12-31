#pragma once

#include "config/config_types.h"
#include "session/session_settings.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>

class CompositorPlatform;

// The lock screen as session actions use it. All four are set from construction (app/session_lock.h).
struct SessionLock {
  // False when the lock could not be requested.
  std::function<bool()> lock;
  std::function<bool()> lockDown;
  // Runs `then` once the session is locked.
  std::function<void(std::function<void()> then)> runAfterLocked;
  std::function<void()> prepareForSleep;
};

struct SessionActionHooks {
  using AsyncHook = std::function<void(std::function<void(bool ok)> done)>;
  AsyncHook onLogout;
  AsyncHook onReboot;
  AsyncHook onShutdown;
  // Around requestSuspendWithoutLock only: PrepareForSleep then skips lock-before-sleep once.
  std::function<void()> onBeforeUnlockedSuspend;
  std::function<void()> onUnlockedSuspendAborted;
  // Before every "reboot", "reboot_uefi" and "shutdown", whoever asked for it. True: it is held back, as somebody else
  // is still logged in and the user is being asked.
  std::function<bool(std::string_view action)> onHold;
  // Before the hooks above. `done(true)`: `run` is not to go on now, as the system updates; it ends here as a failed
  // request, and whoever answered starts it again.
  std::function<void(const SessionAction& run, std::function<void(bool held)> done)> onWait;
};

class SessionActionRunner {
public:
  // Only explicit Launcher actions may ask the authentication agent during a hibernate request.
  enum class PowerInteraction : std::uint8_t { Unattended, Manual };

  explicit SessionActionRunner(CompositorPlatform& platform, SessionLock lock, SessionActionHooks hooks = {});

  [[nodiscard]] const SessionLock& sessionLock() const noexcept { return m_lock; }
  void setHooks(SessionActionHooks hooks);
  void setPowerConfig(const SessionSettings::PowerConfig& power);
  // `failed` runs on the main loop when the action could not start or its command exited non-zero.
  void invoke(const SessionAction& cfg, std::function<void()> failed = {},
              PowerInteraction interaction = PowerInteraction::Unattended) const;
  [[nodiscard]] bool lock() const;
  // Power requests run on a worker thread, one at a time (a request while one runs is ignored). `failed` runs on
  // the main loop when the request could not start.
  // Lock Before Sleep decides whether the session locks first, as for every sleep the session does not start.
  void requestSuspend(std::function<void()> failed = {}) const;
  // For an idle rule with lock_before_suspend = false, the one sleep that goes past Lock Before Sleep.
  void requestSuspendWithoutLock(std::function<void()> failed = {}) const;
  void requestReboot(std::function<void()> failed = {}) const;
  void requestShutdown(std::function<void()> failed = {}) const;
  void requestHibernate(std::function<void()> failed = {}) const;
  void requestFirmwareReboot(bool interactive, std::function<void()> failed = {}) const;
  // "suspend", "reboot" or "shutdown" past other apps' block inhibitors (logind *WithFlags with
  // SD_LOGIND_SKIP_INHIBITORS); polkit may refuse it without admin rights.
  void requestPowerSkippingInhibitors(std::string_view action, std::function<void()> failed = {}) const;
  // Asks for what a later reboot or shutdown needs: a password where the computer's own rules want one.
  // `granted` runs on the main loop; a dismissed prompt runs nothing.
  void authorizeEnd(std::string_view action, std::function<void()> granted) const;
  void lockThenSuspend(std::function<void()> failed = {}) const;

private:
  struct PowerCall {
    // Runs on any thread: it holds copies and never touches the runner.
    std::function<bool()> call;
    // Arms the lock-before-sleep skip on the main loop first.
    bool skipsLock = false;
    // Runs on a worker thread before the hooks; false stops the request so no hook runs for a refused or dismissed
    // authorization prompt. Unset where the call needs none.
    std::function<bool()> authorize;
  };
  enum class PowerRun : std::uint8_t { Idle, Running };

  [[nodiscard]] PowerCall powerCall(
      std::string_view action, PowerInteraction interaction = PowerInteraction::Unattended
  ) const;
  // Authorization, then the hooks, then the call on a worker thread; refused while another one runs.
  void runQueued(
      SessionActionHooks::AsyncHook hook, PowerCall power, std::string_view action, std::function<void()> failed
  ) const;
  // Takes the one power slot. While another request holds it, this one fails.
  [[nodiscard]] bool takePowerRun(std::string_view action, const std::function<void()>& failed) const;
  [[nodiscard]] SessionActionHooks::AsyncHook hookFor(std::string_view action) const;
  [[nodiscard]] bool held(std::string_view action, const std::function<void()>& failed) const;
  // Asks onWait before a request that has a hook; `go` or `drop` runs once.
  void afterWait(
      const SessionActionHooks::AsyncHook& hook, const SessionAction& run, std::function<void()> go,
      std::function<void()> drop
  ) const;
  // A shell command in place of the built-in action. One with a hook holds the power slot until the command starts.
  void runCommand(const SessionAction& run, std::string command, std::function<void()> failed) const;

  CompositorPlatform& m_platform;
  SessionLock m_lock;
  SessionActionHooks m_hooks;
  std::shared_ptr<void> m_aliveGuard = std::make_shared<int>(0);
  // Main loop only.
  mutable PowerRun m_powerRun = PowerRun::Idle;

  std::optional<std::string> m_suspendCommandOverride;
  std::optional<std::string> m_rebootCommandOverride;
  std::optional<std::string> m_shutdownCommandOverride;
  std::optional<std::string> m_hibernateCommandOverride;
  std::optional<std::string> m_suspendThenHibernateCommandOverride;
};
