#include "idle/idle_manager.h"

#include "core/deferred_call.h"
#include "core/log.h"
#include "ext-idle-notify-v1-client-protocol.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <limits>
#include <type_traits>
#include <utility>

namespace {

  constexpr Logger kLog("idle");

  constexpr std::uint32_t kHeartbeatTimeoutMs = 1000;
  constexpr double kMaxIdleTimeoutMs = static_cast<double>(std::numeric_limits<std::uint32_t>::max());

  /// Browsers renew their screensaver inhibit during long playback by dropping it and immediately
  /// taking a new one (Firefox, roughly once a minute, with gaps measured at 370-660ms). Treating such
  /// a gap as a release would restart every idle countdown on each renewal, so a release has to outlive
  /// this window. Kept just above the observed gaps: it is added latency on every genuine pause, and
  /// letting a renewal slip through only costs a countdown restart that playback would suppress anyway.
  constexpr auto kInhibitReleaseDebounce = std::chrono::milliseconds(1000);

  const ext_idle_notification_v1_listener kIdleNotificationListener = {
      .idled = &IdleManager::handleIdled,
      .resumed = &IdleManager::handleResumed,
  };

  const ext_idle_notification_v1_listener kHeartbeatListener = {
      .idled = &IdleManager::handleHeartbeatIdled,
      .resumed = &IdleManager::handleHeartbeatResumed,
  };

  std::uint32_t timeoutSecondsToMilliseconds(double timeoutSeconds) {
    const double timeoutMs = std::clamp(std::ceil(timeoutSeconds * 1000.0), 1.0, kMaxIdleTimeoutMs);
    return static_cast<std::uint32_t>(timeoutMs);
  }

} // namespace

IdleManager::IdleManager() = default;

IdleManager::~IdleManager() {
  clearBehaviors();
  destroyHeartbeat();
}

bool IdleManager::initialize(WaylandConnection& wayland, GraceBeginCallback onBegin, GraceEndCallback onEnd) {
  m_wayland = &wayland;
  m_onGraceBegin = std::move(onBegin);
  m_onGraceEnd = std::move(onEnd);
  if (!m_wayland->hasIdleNotifier()) {
    kLog.info("idle notify protocol unavailable");
  }
  return true;
}

void IdleManager::setActionRunner(ActionRunner runner) { m_actionRunner = std::move(runner); }

void IdleManager::setLiveIdleChangeCallback(std::function<void()> callback) {
  m_onLiveIdleChange = std::move(callback);
}

void IdleManager::notifyLiveIdleChanged() {
  if (m_onLiveIdleChange) {
    m_onLiveIdleChange();
  }
}

void IdleManager::setScreenSaverInhibitLocks(std::int64_t locks) {
  m_appInhibitLocks = std::max<std::int64_t>(0, locks);
  applyInhibitLocks();
}

void IdleManager::setCaffeine(bool on) {
  m_caffeine = on;
  applyInhibitLocks();
}

void IdleManager::applyInhibitLocks() {
  const std::int64_t next = countedAppLocks() + (m_caffeine ? 1 : 0);
  if (inhibitLocks() == next) {
    return;
  }
  const bool wasInhibited = screenSaverInhibited();

  if (next > 0) {
    if (std::holds_alternative<InhibitReleasePending>(m_inhibit)) {
      kLog.debug("screensaver inhibit renewed within debounce; idle countdowns kept running");
    }
    setInhibit(InhibitHeld{.locks = next});
    if (!wasInhibited) {
      // Playback started mid-fade: abort it rather than blanking the screen over a fresh video. The
      // cancelled behaviors return to Waiting and are re-armed when the inhibit is released.
      cancelActiveGrace(true);
      if (m_heartbeatCompositorIdle) {
        notifyLiveIdleChanged();
      }
    }
    return;
  }

  setInhibit(InhibitReleasePending{});
}

bool IdleManager::setInhibit(Inhibit next) {
  const bool pending = std::holds_alternative<InhibitReleasePending>(m_inhibit);
  const bool valid = std::visit(
      [&]<typename To>(const To&) {
        if constexpr (std::is_same_v<To, InhibitHeld>) {
          return true;
        } else if constexpr (std::is_same_v<To, InhibitReleasePending>) {
          return std::holds_alternative<InhibitHeld>(m_inhibit);
        } else {
          return pending;
        }
      },
      next
  );
  if (!valid) {
    return false;
  }
  m_inhibit = std::move(next);
  if (std::holds_alternative<InhibitReleasePending>(m_inhibit)) {
    m_inhibitReleaseTimer.start(kInhibitReleaseDebounce, [this] { applyScreenSaverInhibitRelease(); });
  } else if (pending && std::holds_alternative<InhibitHeld>(m_inhibit)) {
    m_inhibitReleaseTimer.stop();
  }
  return true;
}

void IdleManager::applyScreenSaverInhibitRelease() {
  if (!setInhibit(InhibitReleased{})) {
    return;
  }

  // Notifications that idled while inhibited cannot report idle again before activity resumes, so
  // restart every waiting countdown from the release. Idled behaviors keep waiting for real input to
  // run their resume action.
  kLog.debug("screensaver inhibit released; restarting idle countdowns");
  for (auto& behavior : m_behaviors) {
    if (behavior->phase == BehaviorPhase::Waiting) {
      recreateBehaviorNotification(*behavior);
    }
  }

  // The heartbeat keeps tracking the compositor while inhibited; count live idle from the release so
  // it matches the restarted countdowns.
  if (m_heartbeatCompositorIdle) {
    m_heartbeatIdleSince = std::chrono::steady_clock::now() - std::chrono::milliseconds(kHeartbeatTimeoutMs);
    notifyLiveIdleChanged();
  }
}

void IdleManager::setSessionLocked(bool locked) {
  if (m_sessionLocked == locked) {
    return;
  }
  m_sessionLocked = locked;
  applyInhibitLocks();
  if (!locked) {
    recreateBehaviorNotifications();
    return;
  }

  // Completed actions retain their effects and resume listeners; fades finish on their current schedule.
  for (auto& behavior : m_behaviors) {
    syncBehaviorNotification(*behavior);
  }
}

void IdleManager::setLockedScreenTime(double seconds) {
  if (std::exchange(m_lockedScreenTime, seconds) == seconds || !m_sessionLocked) {
    return;
  }
  for (auto& behavior : m_behaviors) {
    syncBehaviorNotification(*behavior);
  }
}

void IdleManager::setAway(bool away) {
  if (m_away == away) {
    return;
  }
  m_away = away;
  recreateBehaviorNotifications();
}

void IdleManager::setOnBattery(bool onBattery) {
  if (m_onBattery == onBattery) {
    return;
  }
  m_onBattery = onBattery;

  // A behavior for any power source counts on, unless it shares a fade that one for the old source ends.
  const auto followsSource = [](const BehaviorState* behavior) { return behavior->config.power != "any"; };
  const auto* fading = std::get_if<GraceFading>(&m_grace);
  const bool endsFade = fading != nullptr && std::ranges::any_of(fading->behaviors, followsSource);
  std::vector<BehaviorState*> restarted;
  for (const auto& behavior : m_behaviors) {
    if (followsSource(behavior.get()) || (endsFade && behavior->phase == BehaviorPhase::Fading)) {
      restarted.push_back(behavior.get());
    }
  }
  if (endsFade) {
    cancelActiveGrace(true);
  }
  for (auto* behavior : restarted) {
    recreateBehaviorNotification(*behavior);
  }
}

double IdleManager::effectiveTimeoutSeconds(const IdleBehavior& config) const {
  if (m_sessionLocked && std::isfinite(config.lockedTimeoutSeconds) && config.lockedTimeoutSeconds > 0.0) {
    return config.action == "screen_off" ? std::max(config.lockedTimeoutSeconds, m_lockedScreenTime)
                                         : config.lockedTimeoutSeconds;
  }
  return config.timeoutSeconds;
}

std::uint32_t IdleManager::effectiveTimeoutMilliseconds(const IdleBehavior& config) const {
  const double timeout = effectiveTimeoutSeconds(config);
  const bool sourceMatches = config.power == "any" || (config.power == "battery") == m_onBattery;
  if (m_away || !config.enabled || !sourceMatches || !std::isfinite(timeout) || timeout <= 0.0) {
    return 0;
  }
  return timeoutSecondsToMilliseconds(timeout);
}

void IdleManager::reload(const IdleSettings& config) {
  // The new behaviors never see the input that would undo a dimmed or dark screen, so it is undone here.
  cancelActiveGrace(true);
  for (auto& behavior : m_behaviors) {
    if (behavior->phase == BehaviorPhase::Idled) {
      runResumeBehavior(*behavior);
    }
  }
  clearBehaviors();
  m_idleConfig = config;

  if (m_wayland == nullptr) {
    destroyHeartbeat();
    return;
  }
  if (!m_wayland->hasIdleNotifier()) {
    kLog.info("idle notify protocol unavailable; idle behaviors not registered");
    destroyHeartbeat();
    return;
  }
  if (m_wayland->seat() == nullptr) {
    kLog.warn("cannot register idle behaviors without a Wayland seat");
    destroyHeartbeat();
    return;
  }

  for (const auto& behavior : config.behaviors) {
    createBehavior(behavior);
  }
  syncHeartbeat();
}

std::int64_t IdleManager::liveIdleSeconds() const noexcept {
  if (!m_heartbeatCompositorIdle || appInhibited()) {
    return 0;
  }
  const auto elapsed = std::chrono::steady_clock::now() - m_heartbeatIdleSince;
  return std::max<std::int64_t>(1, std::chrono::duration_cast<std::chrono::seconds>(elapsed).count());
}

void IdleManager::syncHeartbeat() {
  destroyHeartbeat();
  if (m_wayland == nullptr || !m_wayland->hasIdleNotifier() || m_wayland->seat() == nullptr) {
    m_heartbeatCompositorIdle = false;
    return;
  }

  m_heartbeatNotification = m_wayland->createIdleNotification(kHeartbeatTimeoutMs);
  if (m_heartbeatNotification == nullptr) {
    kLog.warn("failed to register idle heartbeat for live status");
    return;
  }

  ext_idle_notification_v1_add_listener(m_heartbeatNotification, &kHeartbeatListener, this);
  kLog.debug("registered idle heartbeat ({}ms)", kHeartbeatTimeoutMs);
}

void IdleManager::destroyHeartbeat() {
  if (m_heartbeatNotification != nullptr) {
    ext_idle_notification_v1_destroy(m_heartbeatNotification);
    m_heartbeatNotification = nullptr;
  }
  m_heartbeatCompositorIdle = false;
}

void IdleManager::clearBehaviors() {
  cancelActiveGrace(false);
  for (auto& behavior : m_behaviors) {
    if (behavior->notification != nullptr) {
      ext_idle_notification_v1_destroy(behavior->notification);
      behavior->notification = nullptr;
    }
  }
  m_behaviors.clear();
}

void IdleManager::recreateBehaviorNotification(BehaviorState& behavior) {
  if (m_wayland == nullptr || !m_wayland->hasIdleNotifier() || m_wayland->seat() == nullptr) {
    return;
  }

  // Re-arming an idled behavior (e.g. on unlock) has no natural resume event, so run it here —
  // otherwise screen_off's display-off is never undone and the screen stays black.
  if (behavior.phase == BehaviorPhase::Idled) {
    runResumeBehavior(behavior);
  }

  if (behavior.notification != nullptr) {
    ext_idle_notification_v1_destroy(behavior.notification);
    behavior.notification = nullptr;
  }
  behavior.notificationTimeoutMs = 0;
  behavior.phase = BehaviorPhase::Waiting;

  const auto timeoutMs = effectiveTimeoutMilliseconds(behavior.config);
  if (timeoutMs == 0) {
    return;
  }

  behavior.notification = m_wayland->createIdleNotification(timeoutMs);
  if (behavior.notification == nullptr) {
    kLog.warn("failed to re-register idle behavior '{}'", behavior.config.name);
    return;
  }
  behavior.notificationTimeoutMs = timeoutMs;
  ext_idle_notification_v1_add_listener(behavior.notification, &kIdleNotificationListener, &behavior);
}

void IdleManager::syncBehaviorNotification(BehaviorState& behavior) {
  if (behavior.phase == BehaviorPhase::Waiting
      && behavior.notificationTimeoutMs != effectiveTimeoutMilliseconds(behavior.config)) {
    recreateBehaviorNotification(behavior);
  }
}

void IdleManager::recreateBehaviorNotifications() {
  if (m_wayland == nullptr || !m_wayland->hasIdleNotifier() || m_wayland->seat() == nullptr) {
    return;
  }

  cancelActiveGrace(false);
  for (auto& behavior : m_behaviors) {
    recreateBehaviorNotification(*behavior);
  }
  kLog.debug("idle behavior notifications re-armed");
}

void IdleManager::createBehavior(const IdleBehavior& config) {
  if (!config.enabled) {
    return;
  }
  if (!std::isfinite(config.timeoutSeconds) || config.timeoutSeconds < 0.0) {
    kLog.warn("idle behavior '{}' ignored: timeout must be >= 0 seconds", config.name);
    return;
  }
  if (!std::isfinite(config.lockedTimeoutSeconds) || config.lockedTimeoutSeconds < 0.0) {
    kLog.warn("idle behavior '{}' ignored: locked timeout must be >= 0 seconds", config.name);
    return;
  }
  if (config.timeoutSeconds == 0.0 && config.lockedTimeoutSeconds == 0.0) {
    kLog.debug("idle behavior '{}' disabled by zero timeout", config.name);
    return;
  }
  const ResolvedIdleBehavior resolved = resolveIdleBehaviorActions(config);
  if (resolved.idleAction.kind == IdleActionKind::None) {
    kLog.warn("idle behavior '{}' ignored: needs an action", config.name);
    return;
  }

  auto behavior = std::make_unique<BehaviorState>();
  behavior->owner = this;
  behavior->config = config;
  recreateBehaviorNotification(*behavior);
  kLog.info(
      "registered idle behavior '{}' timeout={}s locked_timeout={}s", config.name, config.timeoutSeconds,
      config.lockedTimeoutSeconds
  );
  m_behaviors.push_back(std::move(behavior));
}

bool IdleManager::runBehavior(BehaviorState& behavior) {
  const ResolvedIdleBehavior resolved = resolveIdleBehaviorActions(behavior.config);
  const bool ok = runAction(behavior.config, resolved.idleAction);
  if (!ok) {
    kLog.warn("idle behavior '{}' action failed", behavior.config.name);
  }
  return ok;
}

void IdleManager::runResumeBehavior(BehaviorState& behavior) {
  const ResolvedIdleBehavior resolved = resolveIdleBehaviorActions(behavior.config);
  if (resolved.resumeAction.kind != IdleActionKind::None && !runAction(behavior.config, resolved.resumeAction)) {
    kLog.warn("idle behavior '{}' native resume action failed", behavior.config.name);
  }
  if (!resolved.resumeCommand.empty()
      && !runAction(
          behavior.config, IdleActionRequest{.kind = IdleActionKind::Command, .command = resolved.resumeCommand}
      )) {
    kLog.warn("idle behavior '{}' resume command failed", behavior.config.name);
  }
}

bool IdleManager::runAction(const IdleBehavior& behavior, const IdleActionRequest& action) const {
  if (action.kind == IdleActionKind::None) {
    return true;
  }
  if (!m_actionRunner) {
    return false;
  }
  return m_actionRunner(behavior, action);
}

void IdleManager::cancelActiveGrace(bool userCancelled) {
  auto* fading = std::get_if<GraceFading>(&m_grace);
  if (fading == nullptr) {
    return;
  }
  const bool willLockSession = fading->willLock;
  for (auto* behavior : fading->behaviors) {
    if (behavior != nullptr) {
      behavior->phase = BehaviorPhase::Waiting;
    }
  }
  setGrace(GraceIdle{});
  if (m_onGraceEnd) {
    m_onGraceEnd(userCancelled, willLockSession);
  }
}

void IdleManager::graceFadeComplete() {
  auto* fading = std::get_if<GraceFading>(&m_grace);
  if (fading == nullptr) {
    return;
  }
  auto behaviors = std::move(fading->behaviors);
  setGrace(GraceIdle{});

  // End grace (and tear down the overlay) before idle actions. Suspend can freeze the process
  // before a deferred hide runs, leaving the opaque layer surface stuck after resume.
  bool willDispatchLockAction = false;
  for (auto* behavior : behaviors) {
    if (behavior == nullptr || behavior->phase != BehaviorPhase::Fading) {
      continue;
    }
    const IdleActionKind idleKind = resolveIdleBehaviorActions(behavior->config).idleAction.kind;
    if (idleKind == IdleActionKind::Lock || idleKind == IdleActionKind::LockAndSuspend) {
      willDispatchLockAction = true;
    }
  }
  if (m_onGraceEnd) {
    m_onGraceEnd(false, willDispatchLockAction);
  }

  for (auto* behavior : behaviors) {
    if (behavior == nullptr || behavior->phase != BehaviorPhase::Fading) {
      continue;
    }
    behavior->phase = BehaviorPhase::Idled;
    kLog.info("idle behavior '{}' triggered after pre-action fade", behavior->config.name);
    (void)runBehavior(*behavior);
  }
}

bool IdleManager::setGrace(Grace next) {
  if (m_grace.index() == next.index()) {
    return false;
  }
  m_grace = std::move(next);
  if (std::holds_alternative<GraceIdle>(m_grace)) {
    m_graceFallbackTimer.stop();
  }
  return true;
}

void IdleManager::joinActiveGrace(BehaviorState& behavior) {
  auto* fading = std::get_if<GraceFading>(&m_grace);
  if (fading == nullptr || std::ranges::contains(fading->behaviors, &behavior)) {
    return;
  }
  const IdleActionKind idleKind = resolveIdleBehaviorActions(behavior.config).idleAction.kind;
  if (idleKind == IdleActionKind::Lock || idleKind == IdleActionKind::LockAndSuspend) {
    fading->willLock = true;
  }
  behavior.phase = BehaviorPhase::Fading;
  fading->behaviors.push_back(&behavior);
}

void IdleManager::handleIdled(void* data, ext_idle_notification_v1* /*notification*/) {
  auto* behavior = static_cast<BehaviorState*>(data);
  if (behavior == nullptr || behavior->owner == nullptr) {
    return;
  }
  if (behavior->phase != BehaviorPhase::Waiting) {
    return;
  }

  IdleManager& self = *behavior->owner;
  if (self.screenSaverInhibited()) {
    kLog.info(
        "idle behavior '{}' suppressed (screensaver inhibit locks={}{})", behavior->config.name,
        self.inhibitLocks(), std::holds_alternative<InhibitReleasePending>(self.m_inhibit) ? ", release pending" : ""
    );
    // Leave the notification idled: real input re-arms it in the compositor, and the inhibit release
    // restarts it. Recreating it here would restart the countdown on every inhibit renewal.
    return;
  }

  const IdleActionKind idleKind = resolveIdleBehaviorActions(behavior->config).idleAction.kind;
  if (self.m_sessionLocked && idleKind == IdleActionKind::Lock) {
    behavior->phase = BehaviorPhase::Idled;
    kLog.info("idle behavior '{}' skipped: the session is already locked", behavior->config.name);
    return;
  }

  assert(self.m_onGraceBegin);
  if (self.hasActiveGrace()) {
    self.joinActiveGrace(*behavior);
    kLog.info("idle behavior '{}' joined active pre-action fade", behavior->config.name);
    return;
  }

  constexpr std::chrono::milliseconds kFade{10'000};
  kLog.info("idle behavior '{}' pre-action fade {}ms", behavior->config.name, kFade.count());
  const bool willLockSession = idleKind == IdleActionKind::Lock || idleKind == IdleActionKind::LockAndSuspend;
  const std::uint64_t generation = ++self.m_graceGeneration;
  self.setGrace(GraceFading{.generation = generation});
  self.joinActiveGrace(*behavior);
  self.m_graceFallbackTimer.start(kFade + std::chrono::milliseconds(250), [&self, generation] {
    if (!self.isGrace(generation)) {
      return;
    }
    kLog.debug("idle pre-action fade fallback completed");
    self.graceFadeComplete();
  });
  self.m_onGraceBegin(behavior->config.name, kFade, willLockSession, [ptr = &self, generation] {
    DeferredCall::callLater([ptr, generation] {
      if (!ptr->isGrace(generation)) {
        return;
      }
      ptr->graceFadeComplete();
    });
  });
}

void IdleManager::handleResumed(void* data, ext_idle_notification_v1* /*notification*/) {
  auto* behavior = static_cast<BehaviorState*>(data);
  if (behavior == nullptr || behavior->owner == nullptr) {
    return;
  }

  IdleManager& self = *behavior->owner;
  if (behavior->phase == BehaviorPhase::Fading) {
    kLog.info("idle behavior '{}' pre-action fade cancelled (user active)", behavior->config.name);
    self.cancelActiveGrace(true);
    for (auto& pending : self.m_behaviors) {
      self.syncBehaviorNotification(*pending);
    }
    return;
  }

  if (behavior->phase != BehaviorPhase::Idled) {
    return;
  }

  behavior->phase = BehaviorPhase::Waiting;
  kLog.info("idle behavior '{}' resumed", behavior->config.name);
  self.runResumeBehavior(*behavior);
  self.syncBehaviorNotification(*behavior);
}

void IdleManager::handleHeartbeatIdled(void* data, ext_idle_notification_v1* /*notification*/) {
  auto* self = static_cast<IdleManager*>(data);
  if (self == nullptr) {
    return;
  }
  // Record idle even while inhibited: ext-idle-notify cannot resend `idled` without an intervening
  // `resumed`, so dropping it here would strand the live status at active until real input.
  self->m_heartbeatCompositorIdle = true;
  // The compositor reports idle only once the heartbeat timeout has already elapsed.
  self->m_heartbeatIdleSince = std::chrono::steady_clock::now() - std::chrono::milliseconds(kHeartbeatTimeoutMs);
  if (!self->appInhibited()) {
    self->notifyLiveIdleChanged();
  }
}

void IdleManager::handleHeartbeatResumed(void* data, ext_idle_notification_v1* /*notification*/) {
  auto* self = static_cast<IdleManager*>(data);
  if (self == nullptr) {
    return;
  }
  self->m_heartbeatCompositorIdle = false;
  self->notifyLiveIdleChanged();
}
