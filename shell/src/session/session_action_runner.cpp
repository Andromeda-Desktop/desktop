#include "session/session_action_runner.h"
#include "protocols/bus_names.h"
#include "core/blocking_pool.h"
#include "util/thread_name.h"

#include "compositors/compositor_detect.h"
#include "compositors/compositor_platform.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "core/process/process.h"
#include "dbus/service_notice.h"
#include "i18n/i18n.h"
#include "notification/notifications.h"
#include "session/session_action_meta.h"
#include "util/string_utils.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace {

  constexpr Logger kLog("session");
  constexpr std::chrono::milliseconds kPowerCommandTimeout{5000};

  enum class PowerLaunchMode {
    Blocking,
    Detached,
  };

  [[nodiscard]] const char* valueOrUnset(const char* value) {
    return value != nullptr && value[0] != '\0' ? value : "<unset>";
  }

  void logActionContext(std::string_view action) {
    const compositors::CompositorKind compositor = compositors::detect();
    kLog.info(
        "{} requested: compositor={} env_hint=\"{}\" xdg_session_id={} user={}", action, compositors::name(compositor),
        compositors::envHint(), valueOrUnset(std::getenv("XDG_SESSION_ID")), Private{valueOrUnset(std::getenv("USER"))}
    );
  }

  void
  logSessionCommandFailure(std::string_view action, std::string_view commandLabel, const process::RunResult& result) {
    if (result.timedOut) {
      kLog.warn("{}: {} timed out after {}ms", action, commandLabel, kPowerCommandTimeout.count());
    } else if (!result.err.empty()) {
      kLog.warn("{}: {} failed with code {}: {}", action, commandLabel, result.exitCode, result.err);
    } else if (!result.out.empty()) {
      kLog.warn("{}: {} failed with code {}: {}", action, commandLabel, result.exitCode, result.out);
    } else {
      kLog.warn("{}: {} failed with code {}", action, commandLabel, result.exitCode);
    }
  }

  // A connection of our own: the shell's system bus belongs to the main loop, and actions run on worker threads.
  constexpr auto kLoginInterface = "org.andromeda.System1.Login";

  std::unique_ptr<sdbus::IProxy> loginProxy(sdbus::IConnection& connection) {
    return sdbus::createProxy(
        connection, sdbus::ServiceName{busname::kSystem1}, sdbus::ObjectPath{"/org/andromeda/System1/Login"}
    );
  }

  using PowerInteraction = SessionActionRunner::PowerInteraction;

  [[nodiscard]] bool isManualHibernate(std::string_view action, PowerInteraction interaction) {
    return interaction == PowerInteraction::Manual && (action == "hibernate" || action == "suspend_then_hibernate");
  }

  void postManualHibernateNotice(std::string_view action, const char* message) {
    DeferredCall::callLater([name = std::string(action), message] {
      // Polkit currently returns AccessDenied both for denied and incomplete approval.
      // Report the outcome without accusing the user or raising a critical alert.
      service_notice::info(
          "Andromeda", i18n::tr(session_action::labelKey(name)), i18n::tr(message), NoticeTarget::Nothing{}
      );
    });
  }

  // `power` is a System1 Login action: reboot, power-off, suspend, hibernate or suspend-then-hibernate.
  [[nodiscard]] bool callPower(
      std::string_view action, const char* power, bool skipInhibitors = false,
      PowerInteraction interaction = PowerInteraction::Manual
  ) {
    const bool manualHibernate = !skipInhibitors && isManualHibernate(action, interaction);
    try {
      const auto connection = sdbus::createSystemBusConnection();
      auto proxy = loginProxy(*connection);
      {
        // The invoker sends the void method call at the end of this scope.
        auto request = proxy->callMethod("Power");
        request.onInterface(kLoginInterface);
        if (manualHibernate) {
          // Give the person time to complete the existing Polkit prompt.
          request.withTimeout(std::chrono::minutes(5));
        }
        request.withArguments(std::string(power), interaction == PowerInteraction::Manual && !skipInhibitors, skipInhibitors);
      }
      kLog.info("{}: logind {} accepted", action, power);
      return true;
    } catch (const sdbus::Error& e) {
      kLog.warn("{}: logind {} failed: {}", action, power, e.what());
      if (manualHibernate) {
        const bool authorization = e.getName() == "org.freedesktop.DBus.Error.AccessDenied";
        postManualHibernateNotice(action, authorization ? "session.errors.hibernate-authorization-incomplete"
                                                        : "session.errors.hibernate-result-unknown");
      }
      return false;
    }
  }

  // "yes", "no", "challenge" (needs polkit), or "na" (not available on this hardware, e.g. no swap).
  [[nodiscard]] bool canPower(
      std::string_view action, const char* power, PowerInteraction interaction = PowerInteraction::Unattended
  ) {
    try {
      const auto connection = sdbus::createSystemBusConnection();
      std::string reply;
      loginProxy(*connection)
          ->callMethod("CanPower")
          .onInterface(kLoginInterface)
          .withArguments(std::string(power))
          .storeResultsTo(reply);
      return reply == "yes" || (interaction == PowerInteraction::Manual && reply == "challenge");
    } catch (const sdbus::Error& e) {
      kLog.warn("{}: logind can {} failed: {}", action, power, e.what());
      return false;
    }
  }

  [[nodiscard]] bool isDismissed(const sdbus::Error& e) {
    return e.getName() == "org.andromeda.System1.Error.AuthorizationCancelled" ||
           e.getName() == "org.freedesktop.PolicyKit1.Error.Cancelled";
  }

  // Asks System1 for the authorization `Power` will need, before the hooks run. False: do not run them. A System1
  // without AuthorizePower leaves the question to Power.
  [[nodiscard]] bool authorizePower(std::string_view action, const char* power, bool interactive, bool notify) {
    try {
      const auto connection = sdbus::createSystemBusConnection();
      loginProxy(*connection)
          ->callMethod("AuthorizePower")
          .onInterface(kLoginInterface)
          .withTimeout(std::chrono::minutes(5))
          .withArguments(std::string(power), interactive);
      return true;
    } catch (const sdbus::Error& e) {
      if (e.getName() == "org.freedesktop.DBus.Error.UnknownMethod") {
        return true;
      }
      if (isDismissed(e)) {
        kLog.debug("{}: authorization dismissed", action);
        return false;
      }
      kLog.warn("{}: authorization failed: {}", action, e.what());
      if (notify) {
        DeferredCall::callLater([name = std::string(action), error = e.getMessage()] {
          service_notice::error(
              "Andromeda", i18n::tr(session_action::labelKey(name)), error, NoticeTarget::Nothing{}
          );
        });
      }
      return false;
    }
  }

  [[nodiscard]] bool callFirmwareReboot(bool interactive) {
    try {
      const auto connection = sdbus::createSystemBusConnection();
      loginProxy(*connection)
          ->callMethod("Power")
          .onInterface(kLoginInterface)
          .withTimeout(std::chrono::minutes(5))
          .withArguments(std::string{"reboot-to-firmware-setup"}, interactive, false);
      return true;
    } catch (const sdbus::Error& e) {
      if (isDismissed(e)) {
        kLog.debug("reboot_uefi: authorization dismissed");
        return false;
      }
      kLog.warn("reboot_uefi: {}", e.what());
      DeferredCall::callLater([error = e.getMessage()] {
        service_notice::error("Andromeda", i18n::tr("session.actions.reboot-uefi"), error, NoticeTarget::Nothing{});
      });
      return false;
    }
  }

  [[nodiscard]] bool runPowerOverride(std::string_view action, const std::string& command, PowerLaunchMode mode) {
    if (mode == PowerLaunchMode::Detached) {
      if (process::runShell(command)) {
        kLog.info("{}: custom override launched", action);
        return true;
      }
      kLog.warn("{}: custom override failed to launch", action);
      return false;
    }

    const process::RunResult result = process::runShellSync(command);
    if (result) {
      kLog.info("{}: custom override accepted", action);
      return true;
    }
    logSessionCommandFailure(action, command, result);
    return false;
  }

  [[nodiscard]] bool runPowerActionResolved(
      std::string_view action, const std::optional<std::string>& commandOverride, const char* power,
      PowerLaunchMode mode, bool checkAvailable, PowerInteraction interaction
  ) {
    if (commandOverride.has_value()) {
      return runPowerOverride(action, *commandOverride, mode);
    }
    if (checkAvailable && !canPower(action, power, interaction)) {
      kLog.warn("{}: logind reports {} unavailable", action, power);
      if (isManualHibernate(action, interaction)) {
        postManualHibernateNotice(action, "session.errors.hibernate-unavailable");
      }
      return false;
    }
    // Keep the interaction policy of non-hibernate actions unchanged.
    return callPower(action, power, false, checkAvailable ? interaction : PowerInteraction::Manual);
  }

  [[nodiscard]] bool requestLock(const SessionLock& sessionLock) {
    logActionContext("lock");
    if (!sessionLock.lock()) {
      kLog.warn("lock: lock screen request failed");
      return false;
    }
    kLog.info("lock: lock screen requested");
    return true;
  }

  void runShellCommand(
      const std::weak_ptr<void>& guard, SessionActionHooks::AsyncHook hook, std::string command,
      std::string_view actionName, std::function<void()> launching, std::function<void()> failed
  ) {
    auto launch = [guard, command = std::move(command), actionName = std::string(actionName),
                   launching = std::move(launching), failed = std::move(failed)] {
      if (launching) {
        launching();
      }
      if (!failed) {
        if (!process::runShell(command)) {
          kLog.warn("{}: command failed", actionName);
        }
        return;
      }
      // A caller that waits on the outcome needs the exit status: tracked, not detached.
      const bool started = process::runShell(
          command, process::RunCallbacks{.onExit = [guard, actionName, failed](const process::RunResult& result) {
            if (!result && !guard.expired()) {
              kLog.warn("{}: command exited with {}", actionName, result.exitCode);
              failed();
            }
          }}
      );
      if (!started) {
        kLog.warn("{}: command failed", actionName);
        failed();
      }
    };
    if (!hook) {
      launch();
      return;
    }
    hook([guard, launch = std::move(launch), actionName = std::string(actionName)](bool ok) {
      if (guard.expired()) {
        return;
      }
      // A failing hook (e.g. killing an app that isn't running) must not block the action.
      if (!ok) {
        kLog.warn("{}: a configured hook failed, continuing", actionName);
      }
      launch();
    });
  }

} // namespace

SessionActionRunner::SessionActionRunner(CompositorPlatform& platform, SessionLock lock, SessionActionHooks hooks)
    : m_platform(platform), m_lock(std::move(lock)), m_hooks(std::move(hooks)) {}

void SessionActionRunner::setHooks(SessionActionHooks hooks) { m_hooks = std::move(hooks); }

void SessionActionRunner::setPowerConfig(const SessionSettings::PowerConfig& power) {
  m_suspendCommandOverride = power.suspend;
  m_rebootCommandOverride = power.reboot;
  m_shutdownCommandOverride = power.shutdown;
  m_hibernateCommandOverride = power.hibernate;
  m_suspendThenHibernateCommandOverride = power.suspendThenHibernate;
}

void SessionActionRunner::invoke(
    const SessionAction& cfg, std::function<void()> failed, PowerInteraction interaction
) const {
  if (cfg.command.has_value() && !StringUtils::trim(*cfg.command).empty()) {
    runCommand(cfg, StringUtils::trim(*cfg.command), std::move(failed));
    return;
  }

  if (cfg.action == "command") {
    kLog.warn("session panel: custom action missing command");
    return;
  }

  if (cfg.action == "logout") {
    runQueued(m_hooks.onLogout, {[platform = &m_platform] { return platform->requestSessionExit(); }}, "logout", failed);
    return;
  }
  if (cfg.action == "suspend") {
    runQueued({}, powerCall("suspend"), "suspend", failed);
    return;
  }
  if (cfg.action == "lock_and_suspend") {
    lockThenSuspend();
    return;
  }
  // A caller that waits on the outcome gets an override's exit status (a detached launch only reports the spawn).
  const std::optional<std::string>& endOverride = cfg.action == "reboot" ? m_rebootCommandOverride
      : cfg.action == "shutdown"                                     ? m_shutdownCommandOverride
                                                                     : std::nullopt;
  if (failed && endOverride.has_value() && !StringUtils::trim(*endOverride).empty()) {
    runCommand(cfg, StringUtils::trim(*endOverride), std::move(failed));
    return;
  }
  if (cfg.action == "reboot") {
    runQueued(m_hooks.onReboot, powerCall("reboot"), "reboot", failed);
    return;
  }
  if (cfg.action == "reboot_uefi") {
    requestFirmwareReboot(false, std::move(failed));
    return;
  }
  if (cfg.action == "shutdown") {
    runQueued(m_hooks.onShutdown, powerCall("shutdown"), "shutdown", failed);
    return;
  }
  if (cfg.action == "hibernate") {
    runQueued({}, powerCall("hibernate", interaction), "hibernate", failed);
    return;
  }
  if (cfg.action == "suspend_then_hibernate") {
    runQueued({}, powerCall("suspend_then_hibernate", interaction), "suspend_then_hibernate", failed);
    return;
  }
  if (cfg.action == "lock" || cfg.action == "lock_down") {
    if (!(cfg.action == "lock_down" ? m_lock.lockDown() : lock())) {
      notify::error(
          kShellNotificationAppName, i18n::tr("session.errors.lock-title"), i18n::tr("session.errors.lock-body"),
          NoticeTarget::SettingsPage{"lock-screen"}
      );
    }
    return;
  }
}

bool SessionActionRunner::held(std::string_view action, const std::function<void()>& failed) const {
  const bool ends = action == "reboot" || action == "reboot_uefi" || action == "shutdown";
  if (!ends || !m_hooks.onHold || !m_hooks.onHold(action)) {
    return false;
  }
  if (failed) {
    DeferredCall::callLaterIfAlive(m_aliveGuard, failed);
  }
  return true;
}

void SessionActionRunner::afterWait(
    const SessionActionHooks::AsyncHook& hook, const SessionAction& run, std::function<void()> go,
    std::function<void()> drop
) const {
  if (!hook || !m_hooks.onWait) {
    go();
    return;
  }
  m_hooks.onWait(
      run,
      [guard = std::weak_ptr<void>(m_aliveGuard), go = std::move(go), drop = std::move(drop)](bool held) {
        if (!guard.expired()) {
          if (held) {
            drop();
          } else {
            go();
          }
        }
      }
  );
}

void SessionActionRunner::runCommand(
    const SessionAction& run, std::string command, std::function<void()> failed
) const {
  if (held(run.action, failed)) {
    return;
  }
  auto hook = hookFor(run.action);
  if (!hook) {
    runShellCommand(m_aliveGuard, {}, std::move(command), run.action, {}, std::move(failed));
    return;
  }
  if (!takePowerRun(run.action, failed)) {
    return;
  }
  const auto release = [this] { m_powerRun = PowerRun::Idle; };
  afterWait(
      hook, run,
      [guard = std::weak_ptr<void>(m_aliveGuard), hook, command = std::move(command), action = run.action, release,
       failed] { runShellCommand(guard, hook, command, action, release, failed); },
      [release, failed] {
        release();
        if (failed) {
          failed();
        }
      }
  );
}

bool SessionActionRunner::takePowerRun(std::string_view action, const std::function<void()>& failed) const {
  if (m_powerRun == PowerRun::Running) {
    kLog.info("{}: another power action runs, ignored", action);
    // The caller waits on the outcome; a request that never runs has failed (deferred, like a failed run).
    if (failed) {
      DeferredCall::callLaterIfAlive(m_aliveGuard, failed);
    }
    return false;
  }
  m_powerRun = PowerRun::Running;
  return true;
}

SessionActionHooks::AsyncHook SessionActionRunner::hookFor(std::string_view action) const {
  if (action == "logout") {
    return m_hooks.onLogout;
  }
  if (action == "reboot" || action == "reboot_uefi") {
    return m_hooks.onReboot;
  }
  if (action == "shutdown") {
    return m_hooks.onShutdown;
  }
  return {};
}

bool SessionActionRunner::lock() const { return requestLock(m_lock); }

SessionActionRunner::PowerCall SessionActionRunner::powerCall(
    std::string_view action, PowerInteraction interaction
) const {
  const auto resolved = [name = std::string(action), interaction](std::optional<std::string> override, const char* power,
                                                     bool checkAvailable = false) {
    return [name, override = std::move(override), power, checkAvailable, interaction] {
      logActionContext(name);
      return runPowerActionResolved(name, override, power, PowerLaunchMode::Detached, checkAvailable, interaction);
    };
  };
  if (action == "suspend") {
    return {resolved(m_suspendCommandOverride, "suspend")};
  }
  if (action == "reboot") {
    PowerCall call{resolved(m_rebootCommandOverride, "reboot")};
    if (!m_rebootCommandOverride.has_value()) {
      call.authorize = [] { return authorizePower("reboot", "reboot", true, false); };
    }
    return call;
  }
  if (action == "shutdown") {
    PowerCall call{resolved(m_shutdownCommandOverride, "power-off")};
    if (!m_shutdownCommandOverride.has_value()) {
      call.authorize = [] { return authorizePower("shutdown", "power-off", true, false); };
    }
    return call;
  }
  if (action == "hibernate") {
    return {resolved(m_hibernateCommandOverride, "hibernate", true)};
  }
  if (action == "suspend_then_hibernate") {
    return {resolved(m_suspendThenHibernateCommandOverride, "suspend-then-hibernate", true)};
  }
  return {[] { return false; }};
}

void SessionActionRunner::runQueued(
    SessionActionHooks::AsyncHook hook, PowerCall power, std::string_view action, std::function<void()> failed
) const {
  if (held(action, failed)) {
    return;
  }
  if (!takePowerRun(action, failed)) {
    return;
  }
  const std::weak_ptr<void> guard = m_aliveGuard;
  auto authorize = std::move(power.authorize);
  auto start = [this, guard, power = std::move(power), action = std::string(action), failed] {
    if (power.skipsLock && m_hooks.onBeforeUnlockedSuspend) {
      m_hooks.onBeforeUnlockedSuspend();
    }
    // The call may block on D-Bus or a command; its result returns to the main loop.
    BlockingPool::instance().run([this, guard, call = power.call, skipsLock = power.skipsLock, action, failed] {
      nameThisThread("dsk-action");
      const bool ok = call();
      DeferredCall::callLaterIfAlive(guard, [this, ok, skipsLock, action, failed] {
        m_powerRun = PowerRun::Idle;
        if (ok) {
          return;
        }
        kLog.warn("{} failed after hooks completed", action);
        if (skipsLock && m_hooks.onUnlockedSuspendAborted) {
          m_hooks.onUnlockedSuspendAborted();
        }
        if (failed) {
          failed();
        }
      });
    });
  };
  auto runHook = [guard, hook, start = std::move(start), action = std::string(action)] {
    if (!hook) {
      start();
      return;
    }
    hook([guard, start, action](bool ok) {
      if (guard.expired()) {
        return;
      }
      // A failing hook (e.g. killing an app that isn't running) must not block the action.
      if (!ok) {
        kLog.warn("{}: a configured hook failed, continuing", action);
      }
      start();
    });
  };
  const auto refused = [this, failed] {
    m_powerRun = PowerRun::Idle;
    if (failed) {
      failed();
    }
  };
  // The wait comes before the authorization: a password typed now would not count for a restart an hour later.
  afterWait(
      hook, {.action = std::string(action)},
      [guard, authorize = std::move(authorize), runHook = std::move(runHook), refused] {
        if (!authorize) {
          runHook();
          return;
        }
        BlockingPool::instance().run([guard, authorize, runHook, refused] {
          nameThisThread("dsk-action");
          const bool granted = authorize();
          DeferredCall::callLaterIfAlive(guard, [granted, runHook, refused] {
            if (granted) {
              runHook();
            } else {
              refused();
            }
          });
        });
      },
      refused
  );
}

void SessionActionRunner::authorizeEnd(std::string_view action, std::function<void()> granted) const {
  auto authorize = powerCall(action).authorize;
  if (!authorize) {
    DeferredCall::callLaterIfAlive(m_aliveGuard, std::move(granted));
    return;
  }
  BlockingPool::instance().run([guard = std::weak_ptr<void>(m_aliveGuard), authorize = std::move(authorize),
                                granted = std::move(granted)] {
    nameThisThread("dsk-action");
    if (authorize()) {
      DeferredCall::callLaterIfAlive(guard, granted);
    }
  });
}

void SessionActionRunner::requestSuspend(std::function<void()> failed) const {
  runQueued({}, powerCall("suspend"), "suspend", std::move(failed));
}

void SessionActionRunner::requestSuspendWithoutLock(std::function<void()> failed) const {
  PowerCall power = powerCall("suspend");
  power.skipsLock = true;
  runQueued({}, std::move(power), "suspend", std::move(failed));
}

void SessionActionRunner::requestReboot(std::function<void()> failed) const {
  runQueued({}, powerCall("reboot"), "reboot", std::move(failed));
}

void SessionActionRunner::requestShutdown(std::function<void()> failed) const {
  runQueued({}, powerCall("shutdown"), "shutdown", std::move(failed));
}

void SessionActionRunner::requestHibernate(std::function<void()> failed) const {
  runQueued({}, powerCall("hibernate"), "hibernate", std::move(failed));
}

void SessionActionRunner::requestFirmwareReboot(bool interactive, std::function<void()> failed) const {
  // Check before the configured reboot hook (e.g. dismissing an app).
  BlockingPool::instance().run([this, guard = std::weak_ptr<void>(m_aliveGuard), interactive, failed = std::move(failed)] {
    nameThisThread("dsk-action");
    const bool supported = canPower(
        "reboot_uefi", "reboot-to-firmware-setup",
        interactive ? PowerInteraction::Manual : PowerInteraction::Unattended
    );
    DeferredCall::callLaterIfAlive(guard, [this, interactive, supported, failed] {
      if (supported) {
        PowerCall call{[interactive] { return callFirmwareReboot(interactive); }};
        call.authorize = [interactive] { return authorizePower("reboot_uefi", "reboot-to-firmware-setup", interactive, true); };
        runQueued(m_hooks.onReboot, std::move(call), "reboot_uefi", failed);
      } else {
        kLog.warn("reboot_uefi: firmware reboot unavailable or not authorized");
        // Preflight has not asked for authorization, so this is never a dismissed prompt.
        if (interactive) {
          service_notice::info("Andromeda", i18n::tr("session.actions.reboot-uefi"),
                               i18n::tr("session.errors.firmware-reboot-unavailable"), NoticeTarget::Nothing{});
        }
        if (failed) {
          failed();
        }
      }
    });
  });
}

void SessionActionRunner::requestPowerSkippingInhibitors(std::string_view action, std::function<void()> failed) const {
  const char* power = action == "suspend" ? "suspend"
      : action == "reboot"                ? "reboot"
      : action == "shutdown"              ? "power-off"
                                          : nullptr;
  if (power == nullptr) {
    if (failed) {
      failed();
    }
    return;
  }
  PowerCall call{[name = std::string(action), power] {
    logActionContext(name);
    return callPower(name, power, true);
  }};
  runQueued({}, std::move(call), action, std::move(failed));
}

void SessionActionRunner::lockThenSuspend(std::function<void()> failed) const {
  m_lock.runAfterLocked([this, failed = std::move(failed)] { requestSuspend(failed); });
  m_lock.prepareForSleep();
}
