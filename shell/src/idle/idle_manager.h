#pragma once

#include "core/timer_manager.h"
#include "idle/idle_action.h"
#include "idle/idle_settings.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

class WaylandConnection;
struct ext_idle_notification_v1;

class IdleManager {
public:
  /// Runs the resolved idle or resume action for this behavior.
  using ActionRunner = std::function<bool(const IdleBehavior& behavior, const IdleActionRequest& action)>;
  /// Starts the pre-action fade overlay; call `onFadeComplete` once every output has finished fading.
  /// `willLockSession` is true when the idle action locks the session, so the caller can capture
  /// a clean desktop snapshot before the overlay fades in.
  using GraceBeginCallback = std::function<void(
      const std::string& behaviorName, std::chrono::milliseconds fadeDuration, bool willLockSession,
      std::function<void()> onFadeComplete
  )>;
  /// `userCancelled` is true when the fade ends without its idle action: input resumed, an inhibit started, or the
  /// settings or the power source changed.
  /// `willLockSession` is true when a pending idle action would lock the session (Lock / LockAndSuspend).
  /// Invoked before idle actions run so the overlay can be torn down before suspend freezes the process.
  using GraceEndCallback = std::function<void(bool userCancelled, bool willLockSession)>;

  IdleManager();
  ~IdleManager();

  IdleManager(const IdleManager&) = delete;
  IdleManager& operator=(const IdleManager&) = delete;

  bool initialize(WaylandConnection& wayland, GraceBeginCallback onBegin, GraceEndCallback onEnd);
  void setActionRunner(ActionRunner runner);
  void setLiveIdleChangeCallback(std::function<void()> callback);
  void reload(const IdleSettings& config);
  /// D-Bus screensaver inhibits (e.g. Chrome video playback). Suppresses idle actions while > 0; a
  /// release restarts waiting countdowns once it outlasts a short debounce that absorbs inhibit renewals.
  /// They do not count while the session is locked: nobody sees the app behind the lock screen.
  void setScreenSaverInhibitLocks(std::int64_t locks);
  /// Caffeine suppresses idle actions like an app inhibit, but leaves liveIdleSeconds counting.
  void setCaffeine(bool on);
  /// Apply locked timeouts without resuming completed actions or resetting unchanged timers.
  void setSessionLocked(bool locked);
  [[nodiscard]] bool sessionLocked() const noexcept { return m_sessionLocked; }
  /// While locked, no behavior turns the screen off sooner than this: the screensaver plays. 0: as configured.
  void setLockedScreenTime(double seconds);
  /// Somebody else is at the screen (switch user): nothing here may dim, lock or suspend their computer.
  void setAway(bool away);
  /// Behaviors with `power = battery` or `ac` run only on that source.
  void setOnBattery(bool onBattery);
  /// Seconds the compositor has reported session-idle (1s heartbeat notification); 0 when active or an app inhibits.
  /// Derived from elapsed monotonic time, so it stays accurate however rarely it is read.
  [[nodiscard]] std::int64_t liveIdleSeconds() const noexcept;
  static void handleIdled(void* data, ext_idle_notification_v1* notification);
  static void handleResumed(void* data, ext_idle_notification_v1* notification);
  static void handleHeartbeatIdled(void* data, ext_idle_notification_v1* notification);
  static void handleHeartbeatResumed(void* data, ext_idle_notification_v1* notification);

private:
  enum class BehaviorPhase : std::uint8_t {
    Waiting,
    Fading,
    Idled,
  };

  struct BehaviorState {
    IdleManager* owner = nullptr;
    IdleBehavior config;
    ext_idle_notification_v1* notification = nullptr;
    std::uint32_t notificationTimeoutMs = 0;
    BehaviorPhase phase = BehaviorPhase::Waiting;
  };

  [[nodiscard]] double effectiveTimeoutSeconds(const IdleBehavior& config) const;
  [[nodiscard]] std::uint32_t effectiveTimeoutMilliseconds(const IdleBehavior& config) const;
  /// True while media holds an inhibit, including the debounce that absorbs inhibit renewals.
  [[nodiscard]] bool screenSaverInhibited() const noexcept { return !std::holds_alternative<InhibitReleased>(m_inhibit); }
  // An app inhibit; Caffeine alone is not one. A pending release still counts, to absorb renewals.
  [[nodiscard]] bool appInhibited() const noexcept { return screenSaverInhibited() && !(m_caffeine && countedAppLocks() == 0); }
  [[nodiscard]] std::int64_t countedAppLocks() const noexcept { return m_sessionLocked ? 0 : m_appInhibitLocks; }
  void applyInhibitLocks();
  void applyScreenSaverInhibitRelease();
  void clearBehaviors();
  void syncHeartbeat();
  void destroyHeartbeat();
  void notifyLiveIdleChanged();
  void createBehavior(const IdleBehavior& config);
  void recreateBehaviorNotification(BehaviorState& behavior);
  void syncBehaviorNotification(BehaviorState& behavior);
  void recreateBehaviorNotifications();
  bool runBehavior(BehaviorState& behavior);
  void runResumeBehavior(BehaviorState& behavior);
  bool runAction(const IdleBehavior& behavior, const IdleActionRequest& action) const;
  void cancelActiveGrace(bool userCancelled);
  void graceFadeComplete();
  void joinActiveGrace(BehaviorState& behavior);
  [[nodiscard]] bool hasActiveGrace() const noexcept { return std::holds_alternative<GraceFading>(m_grace); }
  [[nodiscard]] bool isGrace(std::uint64_t generation) const noexcept {
    const auto* fading = std::get_if<GraceFading>(&m_grace);
    return fading != nullptr && fading->generation == generation;
  }

  struct GraceIdle {};
  // The pre-action fade runs for these behaviors; generation tells stale fade callbacks apart.
  struct GraceFading {
    std::vector<BehaviorState*> behaviors;
    bool willLock = false;
    std::uint64_t generation = 0;
  };
  using Grace = std::variant<GraceIdle, GraceFading>;
  // Idle -> Fading starts a fade; Fading -> Idle ends it and stops the fallback timer.
  bool setGrace(Grace next);

  struct InhibitReleased {};
  struct InhibitHeld {
    std::int64_t locks = 0;
  };
  // The last lock is gone; the release applies after a debounce that absorbs inhibit renewals.
  struct InhibitReleasePending {};
  using Inhibit = std::variant<InhibitReleased, InhibitHeld, InhibitReleasePending>;
  // Released -> Held -> ReleasePending -> Released; a renewal returns ReleasePending to Held.
  bool setInhibit(Inhibit next);
  [[nodiscard]] std::int64_t inhibitLocks() const noexcept {
    const auto* held = std::get_if<InhibitHeld>(&m_inhibit);
    return held == nullptr ? 0 : held->locks;
  }

  WaylandConnection* m_wayland = nullptr;
  ActionRunner m_actionRunner;
  GraceBeginCallback m_onGraceBegin;
  GraceEndCallback m_onGraceEnd;
  std::function<void()> m_onLiveIdleChange;
  IdleSettings m_idleConfig;
  Timer m_graceFallbackTimer;
  Timer m_inhibitReleaseTimer;
  Grace m_grace;
  std::uint64_t m_graceGeneration = 0;
  std::vector<std::unique_ptr<BehaviorState>> m_behaviors;
  ext_idle_notification_v1* m_heartbeatNotification = nullptr;
  bool m_heartbeatCompositorIdle = false;
  std::chrono::steady_clock::time_point m_heartbeatIdleSince;
  Inhibit m_inhibit;
  std::int64_t m_appInhibitLocks = 0;
  bool m_caffeine = false;
  bool m_sessionLocked = false;
  double m_lockedScreenTime = 0.0;
  bool m_onBattery = false;
  bool m_away = false;
};
