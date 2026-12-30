#include "shell/lockscreen/lock_screen.h"
#include "core/blocking_pool.h"
#include "core/sys/secure_wipe.h"
#include "shell/lockscreen/lock_client.h"
#include "util/thread_name.h"

#include "auth/expired_password.h"
#include "auth/face_authenticator.h"
#include "auth/fingerprint_authenticator.h"
#include "compositors/screencopy_util.h"
#include "dbus/link/link_phone_state.h"
#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "config/config_types.h"
#include "core/deferred_call.h"
#include "core/input/key_chord.h"
#include "core/input/keybind_matcher.h"
#include "core/files/wallpaper_library.h"
#include "core/log.h"
#include "core/random.h"
#include "ext-session-lock-v1-client-protocol.h"
#include "protocols/async_file_writer.h"
#include "protocols/xdg_dirs.h"
#include "i18n/i18n.h"
#include "lockscreen/lock_wallpaper.h"
#include "lockscreen/lockscreen_settings.h"
#include "render/render_context.h"
#include "security/secret_store.h"
#include "session/session_settings.h"
#include "widgets/desktop_widget_layout.h"
#include "shell/keyboard_layout_label.h"
#include "shell/lockscreen/lock_surface.h"
#include "shell/lockscreen/lockscreen_session_actions.h"
#include "shell/osd/accessibility_osd.h"
#include "session/session_action_runner.h"
#include "wallpaper/wallpaper_geometry.h"
#include "ui/palette.h"
#include "compositors/shell_wayland_connection.h"
#include "wallpaper/wallpaper_choices.h"
#include "wallpaper/wallpaper_settings.h"
#include "wayland/wayland_seat.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <chrono>
#include <cmath>
#include <format>
#include <fstream>
#include <iterator>
#include <ctime>
#include <string>
#include <thread>
#include <utility>

namespace {

  [[nodiscard]] std::int64_t wallClockMillis() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
  }

  constexpr Logger kLog("lockscreen");

  // For the desktop capture of a requested lock: with the first frame it must fit in the 350 ms that the compositor
  // waits for the lock surfaces (kSurfaceDeadlineMs in its session_lock.cpp).
  constexpr std::chrono::milliseconds kPendingCaptureTimeout{150};
  // Nobody touched the lock screen for this long: the screensaver comes.
  constexpr std::chrono::milliseconds kSaverWait{15000};

  // CLOCK_BOOTTIME counts suspend time but is monotonic, so realtime adjustments
  // can never push an expired grace deadline back into the future.
  std::int64_t bootTimeMillis() {
    timespec ts{};
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return static_cast<std::int64_t>(ts.tv_sec) * 1000 + static_cast<std::int64_t>(ts.tv_nsec) / 1000000;
  }

  // Keys arriving this soon after a resume or output power change are treated as
  // wake keys and never fire lock-screen action shortcuts.
  constexpr std::int64_t kWakeShortcutGuardMillis = 1000;

  Color resolveWallpaperFillColor(const WallpaperConfig& config) {
    // The lockscreen is an ext-session-lock surface: any transparency lets the
    // compositor's "client hasn't painted" fallback (e.g. niri's red) bleed
    // through. With no wallpaper image and no configured fill color, paint an
    // opaque black background so the lock surface is always fully opaque.
    if (!config.fillColor) {
      return rgba(0.0F, 0.0F, 0.0F, 1.0F);
    }
    return resolveColorSpec(*config.fillColor);
  }

  LockscreenTransitionKind renderTransitionKind(LockscreenTransition transition) {
    switch (transition) {
    case LockscreenTransition::Fade:
      return LockscreenTransitionKind::Fade;
    case LockscreenTransition::Wipe:
      return LockscreenTransitionKind::Wipe;
    case LockscreenTransition::Disc:
      return LockscreenTransitionKind::Disc;
    case LockscreenTransition::Stripes:
      return LockscreenTransitionKind::Stripes;
    case LockscreenTransition::Zoom:
      return LockscreenTransitionKind::Zoom;
    case LockscreenTransition::Honeycomb:
      return LockscreenTransitionKind::Honeycomb;
    case LockscreenTransition::Vortex:
      return LockscreenTransitionKind::Vortex;
    case LockscreenTransition::Pixel:
      return LockscreenTransitionKind::Pixel;
    case LockscreenTransition::Diamond:
      return LockscreenTransitionKind::Diamond;
    case LockscreenTransition::Golden:
      return LockscreenTransitionKind::Golden;
    case LockscreenTransition::Melt:
      return LockscreenTransitionKind::Melt;
    }
    std::unreachable();
  }

  // An output can only carry a lock surface once it is complete and has real geometry.
  bool hasUsableOutput(const ShellWaylandConnection& wayland) {
    return std::ranges::any_of(wayland.outputs(), [](const WaylandOutput& output) {
      return output.done && output.output != nullptr && output.hasUsableGeometry();
    });
  }

  const ext_session_lock_v1_listener kSessionLockListener = {
      .locked = &LockScreen::handleLocked,
      .finished = &LockScreen::handleFinished,
  };

  // The one lock stack, shipped by the package (session/pam.d/andromeda-lock); pam_faillock in it counts failures.
  constexpr std::string_view kLockPamService = "andromeda-lock";

  // How long a prompt of the stack waits for the user (a code from a phone) before the check is dropped.
  constexpr std::chrono::minutes kPamPromptTimeout{2};

} // namespace

LockScreen::LockScreen() = default;

LockScreen::~LockScreen() {
  m_aliveGuard.reset();
  invalidatePendingAuthentication();
  clearInstances();
  cancelPendingAfterLocked();
  cancelOutputPowerOff();
  // Never unlocks: a lock process stopped by a signal must leave the session locked.
  releaseLockObject(m_lifecycle.on(LockLifecycle::Event::Abandon).wire);
}

void LockScreen::releaseLockObject(LockLifecycle::Wire wire) {
  if (m_lock == nullptr) {
    return;
  }
  switch (wire) {
  case LockLifecycle::Wire::UnlockAndDestroy:
    ext_session_lock_v1_unlock_and_destroy(m_lock);
    kLog.info("session unlock requested");
    break;
  case LockLifecycle::Wire::Destroy:
    ext_session_lock_v1_destroy(m_lock);
    break;
  case LockLifecycle::Wire::None:
    wl_proxy_destroy(reinterpret_cast<wl_proxy*>(m_lock));
    break;
  }
  m_lock = nullptr;
}

namespace {

  // In the runtime directory: it ends with the boot, as the CLOCK_BOOTTIME in it does.
  [[nodiscard]] std::filesystem::path passwordRequirementPath() {
    const std::string runtime = xdg::runtimeDir();
    return runtime.empty() ? std::filesystem::path{}
                           : std::filesystem::path(runtime) / "andromeda" / "shell" / "password-required";
  }

  void savePasswordRequirement(const PasswordRequirement& requirement) {
    const auto path = passwordRequirementPath();
    if (path.empty() || !andromeda::writeFileReplacing(path, requirement.serialize(), 0600, 0700)) {
      kLog.warn("cannot save when the password is required; a restart of this process forgets it");
    }
  }

  [[nodiscard]] PasswordRequirement loadPasswordRequirement() {
    if (std::ifstream in(passwordRequirementPath()); in) {
      return PasswordRequirement::parse(std::string(std::istreambuf_iterator<char>(in), {}));
    }
    PasswordRequirement requirement;
    requirement.sessionStarted(bootTimeMillis());
    savePasswordRequirement(requirement);
    return requirement;
  }

} // namespace

bool LockScreen::initialize(
    ShellWaylandConnection& wayland, RenderContext* renderContext, ConfigService* configService,
    SharedTextureCache* textureCache, SystemBus* systemBus, CompositorPlatform* compositorPlatform
) {
  m_wayland = &wayland;
  m_renderContext = renderContext;
  m_configService = configService;
  m_textureCache = textureCache;
  m_systemBus = systemBus;
  m_compositorPlatform = compositorPlatform;
  m_user = PamAuthenticator::currentUsername();
  m_passwordRequirement = loadPasswordRequirement();

  if (m_systemBus != nullptr) {
    m_fingerprint = std::make_unique<FingerprintAuthenticator>(*m_systemBus);
    m_fingerprint->setAuthenticatedCallback([this] { acceptBiometric(); });
    m_fingerprint->setStatusCallback([this](const std::string& message, bool isError) {
      handleBiometricStatus(message, isError);
      if (m_fingerprint->lockedOut()) {
        requirePassword(PasswordRequirement::Reason::Attempts);
      }
    });
    m_fingerprint->setAvailabilityCallback([this] { updatePromptOnSurfaces(); });
    m_fingerprint->setActivityCallback([this](BiometricActivity activity) { handleBiometricActivity(false, activity); });
    m_face = std::make_unique<FaceAuthenticator>(*m_systemBus, m_user);
    m_face->setAvailabilityCallback([this] { updatePromptOnSurfaces(); });
    m_face->setAuthenticatedCallback([this] { acceptBiometric(); });
    m_face->setActivityCallback([this](BiometricActivity activity) { handleBiometricActivity(true, activity); });
    m_face->setStatusCallback([this](const std::string& message, bool isError) {
      handleBiometricStatus(message, isError);
      if (m_face->exhausted()) {
        requirePassword(PasswordRequirement::Reason::Attempts);
      }
    });
  }
  return true;
}

void LockScreen::setSessionHooks(
    std::function<void()> onLocked, std::function<void()> onUnlocked, std::function<void()> onLockAborted,
    std::function<void()> onReadyForSleep
) {
  m_onSessionLocked = std::move(onLocked);
  m_onSessionUnlocked = std::move(onUnlocked);
  m_onLockAborted = std::move(onLockAborted);
  m_onReadyForSleep = std::move(onReadyForSleep);
}

void LockScreen::setLoginBoxServices(
    SessionActionRunner* sessionActions, MprisService* mpris, const WeatherService* weather, HttpClient* httpClient
) {
  m_sessionActions = sessionActions;
  m_mpris = mpris;
  m_weather = weather;
  m_httpClient = httpClient;
  for (auto& instance : m_instances) {
    if (instance.surface != nullptr) {
      instance.surface->setLoginBoxServices(m_sessionActions, m_mpris, m_weather, m_httpClient);
    }
  }
}

void LockScreen::setOpenPlayer(LockOpenPlayer openPlayer) {
  m_openPlayer = std::move(openPlayer);
  for (auto& instance : m_instances) {
    if (instance.surface != nullptr) {
      instance.surface->setOpenPlayer(m_openPlayer);
    }
  }
}

void LockScreen::setNoticeProvider(LockNoticeProvider notices) {
  m_notices = std::move(notices);
  for (auto& instance : m_instances) {
    if (instance.surface != nullptr) {
      instance.surface->setNoticeProvider(m_notices);
    }
  }
}

void LockScreen::setTimers(LockTimers timers) {
  m_timers = std::move(timers);
  for (auto& instance : m_instances) {
    if (instance.surface != nullptr) {
      instance.surface->setTimers(m_timers);
    }
  }
}

void LockScreen::setPhoneServices(LinkPhoneState* link) {
  m_link = link;
  for (auto& instance : m_instances) {
    if (instance.surface != nullptr) {
      instance.surface->setPhoneServices(m_link);
    }
  }
}

void LockScreen::setPeople(PeopleService* people) {
  m_people = people;
  for (auto& instance : m_instances) {
    if (instance.surface != nullptr) {
      instance.surface->setPeople(m_people);
    }
  }
}

bool LockScreen::startLock(LockLifecycle::Relock reason, bool relock) {
  return startLock(LockLifecycle::Request{.reason = reason, .relock = relock});
}

bool LockScreen::startLock(const LockLifecycle::Request& request) {
  const LockLifecycle::Relock reason = request.reason;
  const bool relock = request.relock;
  if (remote()) {
    m_remote->lock(relock ? "relock" : "user");
    return true;
  }
  if (m_wayland == nullptr || m_renderContext == nullptr) {
    invalidateDesktopCaptures();
    notifyLockAborted();
    return false;
  }
  // A held lock still takes a stronger reason (phone, sleep) after the lock screen was switched off. A switch to another
  // user always locks: this session stays open behind theirs.
  if (!relock
      && reason != LockLifecycle::Relock::Switch
      && !isLockHeldOrQueued()
      && m_configService != nullptr
      && !isLockScreenEnabled(m_configService->config())) {
    invalidateDesktopCaptures();
    kLog.debug("lock screen disabled");
    notifyLockAborted();
    return false;
  }
  if (m_compositorPlatform != nullptr && m_compositorPlatform->shouldSuppressLockTransition()) {
    suppressEntryTransition();
  }
  if (m_lifecycle.queueRelock(request)) {
    return true;
  }
  if (isActive() || starting()) {
    m_lifecycle.resume(request);
    return true;
  }
  if (!m_wayland->hasSessionLockManager()) {
    invalidateDesktopCaptures();
    kLog.warn("session lock protocol unavailable");
    notifyLockAborted();
    return false;
  }
  (void)m_lifecycle.begin(LockLifecycle::Event::Start, request, bootTimeMillis());
  if (const auto graceFrom = m_lifecycle.graceOpenedAt()) {
    kLog.debug("lock requested, grace starts at {}", *graceFrom);
  }

  const bool primed = std::exchange(m_desktopCapturesPrimed, false);
  if (!primed) {
    invalidateDesktopCaptures();
  }

  // The request goes first: from then on the compositor gives key presses to no window. The desktop stays on screen,
  // and in captures, until the lock surfaces are ready.
  m_lock = ext_session_lock_manager_v1_lock(m_wayland->sessionLockManager());
  if (m_lock == nullptr) {
    kLog.warn("failed to create session lock object");
    abortLockStart();
    notifyLockAborted();
    return false;
  }
  if (ext_session_lock_v1_add_listener(m_lock, &kSessionLockListener, this) != 0) {
    wl_proxy_destroy(reinterpret_cast<wl_proxy*>(m_lock));
    m_lock = nullptr;
    kLog.warn("failed to register session lock listener");
    abortLockStart();
    notifyLockAborted();
    return false;
  }

  (void)m_lifecycle.on(LockLifecycle::Event::Requested);
  m_password.clear();
  m_status = i18n::tr("lockscreen.waiting");
  m_statusKind = StatusKind::Info;
  m_keyNotice.clear();
  wl_display_flush(m_wayland->display());
  kLog.info("session lock requested");
  const auto lockRequest = m_lockRequest.begin();
  // Making a surface can also throw, out of this function.
  armSurfaceCheck();

  if (!primed && shouldCaptureDesktop()) {
    // Dispatches events, so the answer to the request can come in here.
    (void)captureDesktopSnapshots(kPendingCaptureTimeout);
    if (!m_lockRequest.current(lockRequest)) {
      kLog.info("session lock ended while capturing the desktop");
      return isActive();
    }
    if (m_lifecycle.tearingDown()) {
      return true;
    }
  }
  // Locked already: the screen is blank, and the transition would show the desktop again.
  if (m_lifecycle.locked()
      || (m_compositorPlatform != nullptr && m_compositorPlatform->shouldSuppressLockTransition())) {
    suppressEntryTransition();
  }
  chooseTransition();

  if (!hasUsableOutput(*m_wayland)) {
    // The session locks all the same: while this user is away on another VT there is no output, and the desktop must
    // not show when the outputs return. onOutputChange() adds the surfaces then.
    suppressEntryTransition();
    kLog.info("no output for the lock screen; locking without one");
    return true;
  }
  syncInstances();
  if (m_instances.empty()) {
    // Never the desktop: the surface check tries again, then restarts the process.
    kLog.error("no surface for the lock screen; the session stays locked behind the blank");
    return true;
  }
  wl_display_flush(m_wayland->display());
  return true;
}

void LockScreen::unlock() {
  if (remote()) {
    return;
  }
  cancelPendingAfterLocked();
  cancelOutputPowerOff();
  if (!isActive()) {
    m_transitionSuppressed = false;
    invalidateDesktopCaptures();
    return;
  }

  if (unlocking() || m_lifecycle.phase() == LockLifecycle::Phase::Cancelling) {
    return;
  }

  resetGracePeriod();
  invalidatePendingAuthentication();
  stopFingerprint();
  if (!m_pendingDecline.empty() && m_link != nullptr) {
    if (const auto call = m_link->activeCall(); call.has_value() && call->ringing && call->deviceId == m_pendingDecline) {
      m_link->declineCall(m_pendingDecline);
    }
  }
  m_pendingDecline.clear();
  stopFace();

  if (m_lifecycle.phase() == LockLifecycle::Phase::Pending) {
    (void)m_lifecycle.on(LockLifecycle::Event::Unlock);
    kLog.info("session lock request cancelled; unlocking when the compositor answers");
    return;
  }
  (void)m_lifecycle.on(LockLifecycle::Event::Unlock);
  for (auto& instance : m_instances) {
    if (instance.surface != nullptr) {
      instance.surface->startExitTransition(unlockFades());
    }
  }
  tryFinishAnimatedUnlock();
  if (unlocking()) {
    const auto timeoutMs = static_cast<std::int64_t>(std::ceil(kUnlockTransitionDurationMs)) + 300;
    m_unlockTransitionTimer.start(std::chrono::milliseconds(timeoutMs), [this] {
      if (!unlocking()) {
        return;
      }
      kLog.warn("lockscreen exit transition timed out; completing unlock");
      finishUnlock();
    });
  }
}

void LockScreen::finishUnlock() { endLock(LockLifecycle::Event::UnlockDone); }

void LockScreen::endLock(LockLifecycle::Event event) {
  dropPendingKeys();
  m_introWhenScreenOn = {};
  const bool wasLockedInteractive = m_lifecycle.locked();
  if (event == LockLifecycle::Event::Finished) {
    resetGracePeriod();
    cancelPendingAfterLocked();
    cancelOutputPowerOff();
    invalidatePendingAuthentication();
    stopFingerprint();
    stopFace();
  }
  const auto step = m_lifecycle.on(event);
  if (!step.accepted || m_lifecycle.phase() != LockLifecycle::Phase::Idle) {
    return;
  }

  m_unlockTransitionTimer.stop();
  m_saverTimer.stop();
  m_wayland->setCursorHidden(false);
  m_wakePress = false;
  m_surfaceCheckTimer.stop();
  m_unlockFinishQueued = false;
  m_lockRequest.cancel();
  releaseLockObject(step.wire);
  // A post-lock action (e.g. suspend) belongs to this attempt; only a queued relock carries it on.
  if (!m_lifecycle.lockAhead()) {
    cancelPendingAfterLocked();
  }

  m_password.clear();
  m_status.clear();
  m_accountNotice.clear();
  m_statusKind = StatusKind::Info;
  m_keyNotice.clear();
  m_wayland->stopKeyRepeat();
  invalidateDesktopCaptures();
  m_activeTransition.reset();
  m_transitionSuppressed = false;

  // Tear down widgets while lock surfaces still exist. Session hooks run only after
  // isActive() is false so LockscreenWidgetsController::applyVisibility() hides first.
  if (wasLockedInteractive && m_onSessionUnlocked) {
    m_onSessionUnlocked();
  } else if (!wasLockedInteractive && m_onLockAborted) {
    m_onLockAborted();
  }

  clearInstances();
  m_pointerSurface = nullptr;
  wl_display_flush(m_wayland->display());
  const LockLifecycle::Request queued = m_lifecycle.takeQueued();
  if (queued.reason == LockLifecycle::Relock::None) {
    return;
  }
  const bool relocked = queued.reason == LockLifecycle::Relock::Phone ? lockFromPhone(queued.relock)
      : queued.reason == LockLifecycle::Relock::Sleep                 ? lockForSleep(queued.relock)
      : queued.reason == LockLifecycle::Relock::Switch                ? lockForSwitch()
                                                                      : lock(queued.relock);
  if (!relocked) {
    cancelPendingAfterLocked();
  }
}

void LockScreen::onFontChanged() { requestLayout(); }

void LockScreen::requestLayout() {
  for (auto& inst : m_instances) {
    if (inst.surface != nullptr) {
      inst.surface->requestLayout();
    }
  }
}

void LockScreen::requestUpdate() {
  if (saverShown() && wantsAttention()) {
    (void)wakeSaver();
  }
  for (auto& inst : m_instances) {
    if (inst.surface != nullptr) {
      inst.surface->requestUpdate();
    }
  }
}

void LockScreen::forceRepaintAfterResume() {
  for (auto& inst : m_instances) {
    if (inst.surface != nullptr) {
      inst.surface->forceRepaintAfterResume();
    }
  }
}

void LockScreen::onOutputChange() {
  if (!isActive()) {
    invalidateDesktopCaptures();
  }
  // While the lock process holds the lock, this instance has no ext_session_lock_v1 object and so no lock surfaces to
  // sync: every output event would build a LockSurface that fails on the missing lock (incident 2026-12-17: dozens of
  // "failed to create lock surface" warnings as outputs came back after resume).
  if (remote() || !isActive()) {
    return;
  }
  armSurfaceCheck();
  syncInstances();
  updatePromptOnSurfaces();
  applyWallpaperStyleToSurfaces();
  handleSleepReady();
  if (m_lifecycle.locked() && !allSurfacesReady()) {
    armSleepReadyTimeout();
  }
  if (unlocking()) {
    for (auto& instance : m_instances) {
      if (instance.surface != nullptr && !instance.surface->exitTransitionComplete()) {
        instance.surface->startExitTransition(unlockFades());
      }
    }
    tryFinishAnimatedUnlock();
  }
}

void LockScreen::onThemeChanged() {
  if (!isActive()) {
    return;
  }
  for (auto& instance : m_instances) {
    if (instance.surface != nullptr) {
      if (m_configService != nullptr) {
        instance.surface->setWallpaperFillColor(
            resolveWallpaperFillColor(wallpaperSettings(m_configService->config()))
        );
      }
      instance.surface->onThemeChanged();
    }
  }
}

void LockScreen::onDepthMasksChanged() {
  for (auto& instance : m_instances) {
    if (instance.surface != nullptr) {
      instance.surface->depthMasksChanged();
    }
  }
}

void LockScreen::onGpuResourcesInvalidated() {
  if (!isActive()) {
    return;
  }
  for (auto& instance : m_instances) {
    if (instance.surface != nullptr) {
      instance.surface->onGpuResourcesInvalidated();
    }
  }
}

void LockScreen::prepareForGraphicsReset() noexcept {
  for (auto& instance : m_instances) {
    if (instance.surface != nullptr) {
      instance.surface->prepareForGraphicsReset();
    }
  }
}

void LockScreen::onConfigChanged() {
  // Switching the lock screen off never unlocks: it stops the next lock, this one still needs the password.
  if (m_configService == nullptr || !isActive()) {
    return;
  }
  for (auto& instance : m_instances) {
    if (instance.surface != nullptr) {
      applyLockscreenStyle(*instance.surface);
    }
  }
  applyOutputRestriction();
  applyWallpaperStyleToSurfaces();
  syncBiometrics();
  if (!saverAllowed()) {
    (void)wakeSaver();
  }
  requestUpdate();
  requestLayout();
}

void LockScreen::syncBiometrics() {
  if (!m_lifecycle.locked() || unlocking()) {
    return;
  }
  if (!faceEnabled() || (m_face != nullptr && m_face->onRequest() != faceOnRequest())) {
    stopFace();
  }
  startFace();
  if (fingerprintEnabled()) {
    if (!m_authenticating) {
      startFingerprint();
    }
  } else {
    stopFingerprint();
  }
  updatePromptOnSurfaces();
}

void LockScreen::onWallpaperChanged() {
  if (!isActive() || m_configService == nullptr) {
    return;
  }
  applyWallpaperStyleToSurfaces();
  requestLayout();
}

bool LockScreen::saverShown() const noexcept {
  return std::ranges::any_of(m_instances, [](const Instance& instance) {
    return instance.surface != nullptr && instance.surface->saverShown();
  });
}

bool LockScreen::saverAllowed() const {
  return m_configService != nullptr && !m_plain && m_lifecycle.locked() && !unlocking()
      && lockSaverPlays(
             lockscreenSettings(m_configService->config()).screensaver, m_liveConditions.onBattery,
             m_liveConditions.powerSaver
      );
}

bool LockScreen::wantsAttention() const {
  if (m_authenticating || m_pamPrompt.has_value() || !m_password.empty()) {
    return true;
  }
  if (m_link != nullptr) {
    if (const auto call = m_link->activeCall(); call.has_value()) {
      return true;
    }
  }
  if (m_timers.alarms && !m_timers.alarms().empty()) {
    return true;
  }
  return m_timers.list && std::ranges::any_of(m_timers.list(), [](const countdown::Item& item) {
           return item.state == countdown::State::Done;
         });
}

bool LockScreen::wakeSaver(bool instant) {
  const bool shown = saverShown();
  if (shown) {
    kLog.info("screensaver over");
    m_wayland->setCursorHidden(false);
    for (auto& instance : m_instances) {
      if (instance.surface != nullptr) {
        instance.surface->hideSaver(instant);
      }
    }
  }
  waitForSaver();
  return shown;
}

void LockScreen::waitForSaver() {
  m_lastInput = std::chrono::steady_clock::now();
  if (!saverAllowed()) {
    m_saverTimer.stop();
  } else if (!m_saverTimer.active()) {
    m_saverTimer.start(kSaverWait, [this] { showSaver(); });
  }
}

void LockScreen::showSaver() {
  if (!saverAllowed() || saverShown()) {
    return;
  }
  // Input does not restart the timer, as a moving pointer would do so all the time.
  const auto left =
      std::chrono::ceil<std::chrono::milliseconds>(m_lastInput + kSaverWait - std::chrono::steady_clock::now());
  if (left.count() > 0) {
    m_saverTimer.start(left, [this] { showSaver(); });
    return;
  }
  if (m_compositorPlatform != nullptr && m_compositorPlatform->allOutputsOff()) {
    return; // onOutputPowerChanged() waits anew
  }
  if (wantsAttention() || std::ranges::any_of(m_instances, [](const Instance& instance) {
        return instance.surface != nullptr && !instance.surface->isBlackout() && !instance.surface->restsForSaver();
      })) {
    m_saverTimer.start(kSaverWait, [this] { showSaver(); });
    return;
  }
  kLog.info("screensaver on");
  const auto& saver = lockscreenSettings(m_configService->config()).screensaver;
  for (auto& instance : m_instances) {
    if (instance.surface != nullptr) {
      instance.surface->showSaver(wallpaper_library::themed(saver.picture, isLightPalette()), saver.clock);
    }
  }
  m_wayland->setCursorHidden(true);
}

void LockScreen::onPointerEvent(const PointerEvent& event) {
  wl_surface* const eventSurface = WaylandSurface::wlOf(event.surface);
  if (!isActive() || !m_lifecycle.locked() || unlocking()) {
    return;
  }
  // The surface under a pointer that rests gets Enter too; only what a hand does counts.
  if (event.type != PointerEvent::Type::Enter && event.type != PointerEvent::Type::Leave) {
    const bool woke = wakeSaver();
    if (event.type == PointerEvent::Type::Button) {
      if (event.pressed) {
        m_wakePress = woke;
      }
      // What it would press was not in sight.
      if (m_wakePress && !isInGracePeriod()) {
        m_wakePress = event.pressed;
        m_pointerSurface = eventSurface != nullptr ? eventSurface : m_pointerSurface;
        return;
      }
    }
  }

  if (event.type == PointerEvent::Type::Enter && event.surface != nullptr) {
    m_pointerSurface = eventSurface;
    m_pointerEnterX = event.sx;
    m_pointerEnterY = event.sy;
  } else if (event.type == PointerEvent::Type::Leave && eventSurface == m_pointerSurface) {
    m_pointerSurface = nullptr;
  } else if (
      (event.type == PointerEvent::Type::Button || event.type == PointerEvent::Type::Axis) && event.surface != nullptr
  ) {
    m_pointerSurface = eventSurface;
  }

  if (event.type == PointerEvent::Type::Button && m_face != nullptr && faceEnabled() && !faceOnRequest()) {
    m_face->onUserActivity();
  }

  if (event.type == PointerEvent::Type::Motion && isInGracePeriod()) {
    const double dx = event.sx - m_pointerEnterX;
    const double dy = event.sy - m_pointerEnterY;
    if (std::sqrt(dx * dx + dy * dy) > 5.0) {
      tryGraceUnlock();
      return;
    }
  }

  wl_surface* target = eventSurface != nullptr ? eventSurface : m_pointerSurface;
  if (target == nullptr) {
    return;
  }

  for (auto& instance : m_instances) {
    if (instance.surface->wlSurface() == target) {
      if (!instance.surface->transitionInputReady()) {
        return;
      }
      instance.surface->onPointerEvent(event);
      return;
    }
  }
}

bool LockScreen::onTouchEvent(const TouchEvent& event) {
  if (!isActive() || !m_lifecycle.locked() || unlocking() || isInGracePeriod()) {
    return false;
  }
  if (const bool woke = wakeSaver(); woke && event.phase == TouchEvent::Phase::Down) {
    return true; // only that
  }
  for (auto& instance : m_instances) {
    if (instance.surface->wlSurface() == static_cast<wl_surface*>(event.nativeSurface)) {
      if (event.phase == TouchEvent::Phase::Down && !instance.surface->transitionInputReady()) {
        return false;
      }
      if (!instance.surface->onTouchEvent(event)) {
        return false;
      }
      // Keys go to the surface that was touched last, as with the pointer.
      m_pointerSurface = instance.surface->wlSurface();
      return true;
    }
  }
  return false;
}

void LockScreen::onKeyboardEvent(const KeyboardEvent& event) {
  if (!isActive() || unlocking()) {
    return;
  }
  if (!m_lifecycle.locked()) {
    return;
  }
  if (!event.pressed) {
    for (auto& instance : m_instances) {
      if (instance.surface != nullptr) {
        instance.surface->onKeyReleased(event.key);
      }
    }
    return;
  }
  if (m_face != nullptr && faceEnabled() && !faceOnRequest()) {
    m_face->onUserActivity();
  }

  const bool woke = wakeSaver();
  if (isInGracePeriod()) {
    tryGraceUnlock();
    return;
  }
  // A letter starts the password; Space, Enter, Escape and the like only bring the lock screen back.
  if (woke && (event.utf32 == U' ' || !isPlainPrintableKey(event.utf32, event.modifiers, event.preedit))) {
    return;
  }

  LockSurface* targetSurface = nullptr;
  if (m_pointerSurface != nullptr) {
    for (auto& instance : m_instances) {
      if (instance.surface != nullptr
          && !instance.surface->isBlackout()
          && instance.surface->wlSurface() == m_pointerSurface) {
        targetSurface = instance.surface.get();
        break;
      }
    }
  }
  if (targetSurface == nullptr) {
    for (auto& instance : m_instances) {
      if (instance.surface != nullptr && !instance.surface->isBlackout()) {
        targetSurface = instance.surface.get();
        break;
      }
    }
  }
  if (targetSurface == nullptr) {
    return;
  }
  // Keys typed while the lock animates in wait for it, so a password typed right after locking keeps every key.
  if (!targetSurface->transitionInputReady()) {
    if (m_pendingKeys.size() < kMaxPendingKeys) {
      m_pendingKeys.reserve(kMaxPendingKeys);
      m_pendingKeys.push_back(event);
    }
    return;
  }
  replayPendingKeys();
  if (targetSurface->onChromeKey(event)) {
    return;
  }

  // The password field always owns plain printable keys; Space is a Validate
  // chord but must type a space, not submit (passwords may contain spaces).
  if (!isPlainPrintableKey(event.utf32, event.modifiers, event.preedit)
      && KeybindMatcher::matches(KeybindAction::Validate, event.sym, event.modifiers)) {
    tryAuthenticate();
    return;
  }

  // Cancel clears a non-empty password before any action shortcut bound to the
  // same key can fire, so a stray key mid-password never runs a session action.
  const bool cancel = KeybindMatcher::matches(KeybindAction::Cancel, event.sym, event.modifiers);
  if ((!cancel || (m_password.empty() && !m_pamPrompt.has_value()))
      && !isPlainPrintableKey(event.utf32, event.modifiers, event.preedit)
      && tryActionShortcut(event.sym, event.modifiers)) {
    return;
  }

  if (cancel && m_pamPrompt.has_value() && m_password.empty()) {
    // Back to the password; the check ends with a cancelled result.
    m_pamPrompt->channel->cancel();
    return;
  }

  if (cancel) {
    m_password.clear();
    m_status = i18n::tr("lockscreen.password-cleared");
    m_statusKind = StatusKind::Info;
    updatePromptOnSurfaces();
    for (auto& instance : m_instances) {
      if (instance.surface != nullptr) {
        instance.surface->endUnlocking();
      }
    }
    return;
  }

  targetSurface->onKeyboardEvent(event);
}

bool LockScreen::tryActionShortcut(std::uint32_t sym, std::uint32_t modifiers) {
  if (m_sessionActions == nullptr || m_configService == nullptr) {
    return false;
  }
  const auto actions =
      lockscreen::resolveSessionActions(sessionSettings(m_configService->config()).actions, defaultSessionActions());
  const auto match = std::ranges::find_if(actions, [sym, modifiers](const SessionAction& row) {
    return row.lockscreenShortcut.has_value() && keyChordMatches(*row.lockscreenShortcut, sym, modifiers);
  });
  if (match == actions.end()) {
    return false;
  }
  // A key that wakes the screen must only wake it: suspending again on the wake
  // key would trap the user in a sleep loop.
  const bool outputsOff = m_compositorPlatform != nullptr && m_compositorPlatform->shouldSuppressLockTransition();
  if (outputsOff || (m_wokeAtMillis > 0 && bootTimeMillis() < m_wokeAtMillis + kWakeShortcutGuardMillis)) {
    kLog.debug("ignoring lock-screen shortcut for \"{}\": outputs waking", match->action);
    return true;
  }
  kLog.info("lock-screen shortcut invoking \"{}\"", match->action);
  bool refused = false;
  for (auto& instance : m_instances) {
    refused = instance.surface->refuseForOthers(match->action) || refused;
  }
  if (!refused) {
    m_sessionActions->invoke(*match);
  }
  return true;
}

void LockScreen::markOutputsWoke() {
  if (remote()) {
    m_remote->outputsWoke();
    return;
  }
  m_wokeAtMillis = bootTimeMillis();
}

bool LockScreen::remote() const noexcept {
  return m_remote != nullptr && m_remote->delegating() && (m_remote->owned() || m_remote->locked())
      && m_lifecycle.phase() == LockLifecycle::Phase::Idle;
}

void LockScreen::setRemote(LockClient* client) {
  m_remote = client;
  if (m_remote == nullptr) {
    return;
  }
  m_remote->setFailedAttemptsCallback([this](const std::vector<std::int64_t>& rejectedAtMs) {
    m_rejectedAt.insert(m_rejectedAt.end(), rejectedAtMs.begin(), rejectedAtMs.end());
  });
  m_remote->setStateCallback([this](const std::string& state) {
    if (state == "locked") {
      if (auto after = std::exchange(m_remoteAfterLocked, nullptr)) {
        after();
      }
      if (m_onSessionLocked) {
        m_onSessionLocked();
      }
      if (m_onReadyForSleep) {
        m_onReadyForSleep();
      }
      return;
    }
    // Any other state ends the request the parked callback waited for, whichever mode this instance is in now.
    dropRemoteAfterLocked(state);
    // A request refused while this instance holds its own lock says nothing about the session.
    if (!remote()) {
      return;
    }
    if (state == "unlocked" && m_onSessionUnlocked) {
      m_onSessionUnlocked();
    } else if (state == "aborted" && m_onLockAborted) {
      m_onLockAborted();
    }
  });
}

bool LockScreen::isActive() const noexcept { return remote() ? m_remote->active() : m_lifecycle.active(); }

bool LockScreen::isLockHeldOrQueued() const noexcept {
  return remote() ? m_remote->active() : m_lifecycle.lockAhead();
}

bool LockScreen::isInGracePeriod() const noexcept {
  const auto graceFrom = m_lifecycle.graceOpenedAt();
  if (m_lifecycle.reason() != LockLifecycle::Relock::Plain || !m_lifecycle.locked() || !graceFrom) {
    return false;
  }
  if (m_configService == nullptr || lockscreenSettings(m_configService->config()).gracePeriodSeconds <= 0) {
    return false;
  }
  // Boottime deadline, evaluated fresh on every interaction: a cached timestamp
  // would keep the grace window alive indefinitely.
  const std::int64_t windowMillis =
      static_cast<std::int64_t>(lockscreenSettings(m_configService->config()).gracePeriodSeconds) * 1000;
  return bootTimeMillis() < *graceFrom + windowMillis;
}

void LockScreen::tryGraceUnlock() {
  if (!isInGracePeriod()) {
    return;
  }
  kLog.info("unlocking within grace period (lockedAt={})", m_lifecycle.graceOpenedAt().value_or(0));
  unlock();
}

void LockScreen::resetGracePeriod() { m_lifecycle.revokeGrace(); }

void LockScreen::onSessionSleep(bool sleeping) {
  if (m_fingerprint != nullptr) {
    m_fingerprint->onSleep(sleeping);
  }
  if (m_face != nullptr) {
    m_face->onSleep(sleeping);
  }
}

void LockScreen::onSystemResumed() {
  if (m_lifecycle.graceOpenedAt() && m_lifecycle.reason() == LockLifecycle::Relock::Plain) {
    kLog.info("system resumed; revoking passwordless grace period");
  }
  markOutputsWoke();
  resetGracePeriod();
  // The timer stood still during the sleep.
  syncPasswordRequirement();
  cancelPendingAfterLocked();
  dropRemoteAfterLocked("system resumed");
  cancelOutputPowerOff();
  if (const LockIntro intro = wakeIntro(); m_lifecycle.locked() && intro.any()) {
    playIntroWhenSeen(intro);
  }
}

void LockScreen::playIntroWhenSeen(LockIntro intro) {
  // The system resumes before the screen lights (it waits for a key or the touchpad): a play started now would run its
  // course on a dark screen.
  if (m_compositorPlatform != nullptr && m_compositorPlatform->shouldSuppressLockTransition()) {
    kLog.debug("greeting and logo wait for the screens to come on");
    m_introWhenScreenOn = intro;
    for (auto& instance : m_instances) {
      if (instance.surface != nullptr) {
        instance.surface->holdIntro(intro);
      }
    }
    return;
  }
  m_introWhenScreenOn = {};
  for (auto& instance : m_instances) {
    if (instance.surface != nullptr) {
      instance.surface->playIntro(intro);
    }
  }
}

LockIntro LockScreen::wakeIntro() const {
  if (m_configService == nullptr || lockscreenSettings(m_configService->config()).theme != "andromeda") {
    return {};
  }
  const LockscreenConfig& lock = lockscreenSettings(m_configService->config());
  return {.greeting = lock.greeting && lock.greetingOnWake, .logo = lock.logo, .eye = lockEyeShown(lock)};
}

LockIntro LockScreen::lockIntro() const {
  if (m_configService == nullptr || lockscreenSettings(m_configService->config()).theme != "andromeda") {
    return {};
  }
  const LockscreenConfig& lock = lockscreenSettings(m_configService->config());
  return {.greeting = lock.greeting && lock.greetingOnLock, .eye = lockEyeShown(lock)};
}

void LockScreen::setStatus(AuthColumn::Status status) {
  if (m_statusIsland == status) {
    return;
  }
  m_statusIsland = std::move(status);
  for (auto& instance : m_instances) {
    if (instance.surface != nullptr) {
      instance.surface->setStatus(m_statusIsland);
    }
  }
}

void LockScreen::setClockGradient(std::uint32_t from, std::uint32_t to) {
  m_clockGradientFrom = from;
  m_clockGradientTo = to;
  for (auto& instance : m_instances) {
    if (instance.surface != nullptr) {
      instance.surface->setClockGradient(from, to);
    }
  }
}

bool LockScreen::lockFromPhone(bool relock) {
  if (remote()) {
    m_remote->lock("phone");
    return true;
  }
  if (m_lifecycle.queueRelock({.reason = LockLifecycle::Relock::Phone, .relock = relock})) {
    return true;
  }
  stopFingerprint();
  stopFace();
  const bool ok = startLock(LockLifecycle::Relock::Phone, relock);
  if (ok && m_lifecycle.locked()) {
    m_status = i18n::tr("lockscreen.password-required");
    m_statusKind = StatusKind::Info;
    updatePromptOnSurfaces();
  }
  return ok;
}

bool LockScreen::lockDown() {
  if (remote()) {
    m_remote->lock("lockdown");
    return true;
  }
  if (!lockForSleep()) {
    return false;
  }
  requirePassword(PasswordRequirement::Reason::LockDown);
  return true;
}

PasswordRequirement::Reason LockScreen::passwordReason() const noexcept {
  return passwordOnly() ? PasswordRequirement::Reason::Phone : m_passwordRequirement.reason(bootTimeMillis());
}

void LockScreen::requirePassword(PasswordRequirement::Reason reason) {
  const PasswordRequirement before = m_passwordRequirement;
  m_passwordRequirement.require(reason);
  if (m_passwordRequirement == before) {
    return;
  }
  kLog.info("face and fingerprint stay off until a password unlock");
  savePasswordRequirement(m_passwordRequirement);
  syncPasswordRequirement();
}

void LockScreen::syncPasswordRequirement() {
  m_passwordAgeTimer.stop();
  if (!m_lifecycle.locked() || unlocking()) {
    return;
  }
  if (biometricsAllowed()) {
    m_passwordAgeTimer.start(
        std::chrono::milliseconds(m_passwordRequirement.remainingMillis(bootTimeMillis())),
        [this] { syncPasswordRequirement(); }
    );
    return;
  }
  stopFingerprint();
  stopFace();
  updatePromptOnSurfaces();
}

bool LockScreen::lockForSleep(bool relock) {
  if (remote()) {
    m_remote->lock("sleep");
    return true;
  }
  if (m_lifecycle.queueRelock({.reason = LockLifecycle::Relock::Sleep, .relock = relock})) {
    return true;
  }
  return startLock(LockLifecycle::Relock::Sleep, relock);
}

bool LockScreen::lockForSwitch() {
  if (remote()) {
    m_remote->lock("switch");
    return true;
  }
  // System1 waits 5 s for each of two locks and 15 s for the login service.
  m_leavingTimer.start(std::chrono::seconds(26), [this] {
    m_leavingTimer.stop(); // a timer still counts as active in its own callback
    syncBiometrics();
  });
  dropAuthentication();
  syncBiometrics();
  if (m_lifecycle.queueRelock({.reason = LockLifecycle::Relock::Switch})) {
    return true;
  }
  return startLock(LockLifecycle::Relock::Switch, false);
}

void LockScreen::setAway(bool away) {
  m_leavingTimer.stop();
  m_away = away;
  if (away) {
    dropAuthentication();
  }
  syncBiometrics();
}

// A check that ends after its user has left would open the session behind somebody else's back.
void LockScreen::dropAuthentication() {
  if (!m_lifecycle.locked() || unlocking()) {
    return;
  }
  if (m_authenticating) {
    // "Checking" goes with the check; both callers redraw the prompt next.
    m_status.clear();
    m_statusKind = StatusKind::Info;
  }
  invalidatePendingAuthentication();
  m_password.clear();
}

bool LockScreen::isSessionLocked() const noexcept { return remote() ? m_remote->locked() : m_lifecycle.locked(); }

bool LockScreen::isReadyForSleep() const {
  return remote() ? m_remote->locked() : (m_lifecycle.locked() && !unlocking() && allSurfacesReady());
}

void LockScreen::prepareForSleep() {
  if (remote()) {
    return;
  }
  resetGracePeriod();
  endPeeks();
  // Nobody sees the enter transition before sleep; waiting for it holds the suspend for its full length. With no lock
  // held or on its way there is nothing to suppress: the flag would only strip the transition from the next lock.
  if (!isReadyForSleep() && m_lifecycle.lockAhead()) {
    suppressEntryTransition();
  }
  if (isReadyForSleep()) {
    handleSleepReady();
  } else if (m_lifecycle.locked()) {
    armSleepReadyTimeout();
  }
}

void LockScreen::endPeeks() {
  for (auto& instance : m_instances) {
    if (instance.surface != nullptr) {
      instance.surface->endPeek();
    }
  }
}

void LockScreen::suppressEntryTransition() {
  if (m_transitionSuppressed || unlocking()) {
    return;
  }
  m_transitionSuppressed = true;
  m_activeTransition.reset();
  invalidateDesktopCaptures();
  for (auto& instance : m_instances) {
    if (instance.surface != nullptr) {
      instance.surface->suppressEntryTransition();
    }
  }
  kLog.debug("desktop lock transition suppressed for powered-off outputs");
}

void LockScreen::setLiveConditions(const LiveConditions& now) {
  m_liveConditions = now;
  applyLivePace();
  if (!isActive()) {
    return;
  }
  if (!saverAllowed()) {
    (void)wakeSaver();
  } else if (!saverShown() && !m_saverTimer.active()) {
    waitForSaver();
  }
}

void LockScreen::applyLivePace() {
  if (m_configService == nullptr || m_instances.empty()) {
    return;
  }
  const auto outputs = m_compositorPlatform != nullptr ? m_compositorPlatform->outputPowerStates()
                                                       : std::unordered_map<std::string, bool>{};
  for (const auto& instance : m_instances) {
    if (instance.surface == nullptr) {
      continue;
    }
    LivePace pace = livePace(wallpaperSettings(m_configService->config()).live, m_liveConditions);
    const auto power = outputs.find(instance.connectorName);
    pace.plays = pace.plays && !instance.surface->isBlackout() && (power == outputs.end() || power->second);
    instance.surface->setLivePace(pace);
  }
}

void LockScreen::onOutputPowerChanged() {
  if (m_compositorPlatform == nullptr) {
    return;
  }
  if (isActive()) {
    // The screen wakes to the lock screen, not to what played before it went off.
    (void)wakeSaver(m_compositorPlatform->allOutputsOff());
  }
  if (!m_compositorPlatform->shouldSuppressLockTransition()) {
    markOutputsWoke();
    if (m_introWhenScreenOn.any() && m_lifecycle.locked()) {
      playIntroWhenSeen(m_introWhenScreenOn);
    }
    return;
  }
  endPeeks();
  if (isActive() || starting()) {
    suppressEntryTransition();
  } else {
    invalidateDesktopCaptures();
  }
}

void LockScreen::prepareForOutputPowerOff(std::function<void(bool)> done) {
  if (remote()) {
    m_remote->prepareOutputPowerOff(std::move(done));
    return;
  }
  cancelOutputPowerOff();
  if (!done) {
    return;
  }
  if (unlocking()) {
    done(false);
    return;
  }
  if (!isActive() && !starting()) {
    invalidateDesktopCaptures();
    done(true);
    return;
  }
  endPeeks();
  m_pendingOutputPowerOff = std::move(done);
  suppressEntryTransition();
  armOutputPowerOffTimeout();
  flushPendingOutputPowerOff();
}

void LockScreen::cancelOutputPowerOff() {
  if (remote()) {
    m_remote->cancelOutputPowerOff();
  }
  m_outputPowerOffEpoch.advance();
  m_outputPowerOffQueued = false;
  m_outputPowerOffTimer.stop();
  if (m_pendingOutputPowerOff) {
    auto pending = std::move(m_pendingOutputPowerOff);
    m_pendingOutputPowerOff = {};
    pending(false);
  }
}

void LockScreen::armOutputPowerOffTimeout() {
  if (m_outputPowerOffTimer.active() || !m_pendingOutputPowerOff) {
    return;
  }
  // Longer than the compositor waits before it calls a session locked that has an output without a frame.
  m_outputPowerOffTimer.start(std::chrono::seconds(4), [this] {
    // Locked, every screen shows the lock or the compositor's blank: one surface that draws no frame (its output is
    // off already, or the GPU hangs) must not keep all screens lit.
    if (m_lifecycle.locked() && !unlocking() && m_pendingOutputPowerOff) {
      kLog.warn("a lock surface drew no frame before the deadline; the outputs power off without it");
      m_outputPowerOffEpoch.advance();
      m_outputPowerOffQueued = false;
      std::exchange(m_pendingOutputPowerOff, {})(true);
      return;
    }
    kLog.warn("output power-off cancelled: safe lock frame was not acknowledged before the deadline");
    cancelOutputPowerOff();
  });
}

void LockScreen::flushPendingOutputPowerOff() {
  if (!m_pendingOutputPowerOff || m_outputPowerOffQueued || ((!isReadyForSleep()) && (isActive() || starting()))) {
    return;
  }
  m_outputPowerOffQueued = true;
  const auto epoch = m_outputPowerOffEpoch.ticket();
  DeferredCall::callLaterIfAlive(m_aliveGuard, [this, epoch] {
    if (!m_outputPowerOffEpoch.current(epoch)) {
      return;
    }
    m_outputPowerOffQueued = false;
    if ((isActive() || starting()) && !isReadyForSleep()) {
      return;
    }
    m_outputPowerOffTimer.stop();
    auto pending = std::move(m_pendingOutputPowerOff);
    m_pendingOutputPowerOff = {};
    pending(true);
  });
}

void LockScreen::armSleepReadyTimeout() {
  if (!m_lifecycle.locked() || unlocking() || m_suspendTimeoutTimer.active()) {
    return;
  }
  const auto animationMs =
      m_activeTransition.has_value() ? static_cast<std::int64_t>(std::ceil(kLockTransitionDurationMs)) : 0;
  m_suspendTimeoutTimer.start(std::chrono::milliseconds(animationMs) + std::chrono::seconds(3), [this] {
    if (!m_lifecycle.locked() || unlocking()) {
      return;
    }
    if (allSurfacesReady()) {
      handleSleepReady();
      return;
    }
    kLog.warn("lock screen did not acknowledge its revealed frame before the sleep deadline");
    if (m_onReadyForSleep) {
      m_onReadyForSleep();
    }
    dispatchPendingAfterLocked(true);
  });
}

void LockScreen::handleSleepReady() {
  if (!isReadyForSleep()) {
    return;
  }
  m_suspendTimeoutTimer.stop();
  kLog.debug("lock screen ready for sleep");
  if (m_onReadyForSleep) {
    m_onReadyForSleep();
  }
  (void)tryFlushPendingAfterLocked();
  flushPendingOutputPowerOff();
}

bool LockScreen::tryFlushPendingAfterLocked() {
  if (m_pendingAfterLocked && isReadyForSleep()) {
    dispatchPendingAfterLocked();
    return true;
  }
  return false;
}

void LockScreen::handleTransitionStateChanged() {
  if (unlocking()) {
    tryFinishAnimatedUnlock();
    return;
  }
  if (!m_pendingKeys.empty()) {
    DeferredCall::callLaterIfAlive(m_aliveGuard, [this] { replayPendingKeys(); });
  }
}

void LockScreen::replayPendingKeys() {
  if (m_pendingKeys.empty()) {
    return;
  }
  const bool ready = std::ranges::any_of(m_instances, [](const Instance& instance) {
    return instance.surface != nullptr && !instance.surface->isBlackout() && instance.surface->transitionInputReady();
  });
  if (!ready) {
    return;
  }
  std::vector<KeyboardEvent> keys;
  keys.swap(m_pendingKeys);
  for (const KeyboardEvent& key : keys) {
    onKeyboardEvent(key);
  }
  util::secureWipe(keys.data(), keys.size() * sizeof(KeyboardEvent));
}

void LockScreen::typeOnScreen(const KeyboardEvent& event) {
  if (!event.pressed || m_pendingKeys.size() >= kMaxPendingKeys) {
    return;
  }
  m_pendingKeys.reserve(kMaxPendingKeys);
  m_pendingKeys.push_back(event);
  DeferredCall::callLaterIfAlive(m_aliveGuard, [this] { replayPendingKeys(); });
}

void LockScreen::dropPendingKeys() {
  util::secureWipe(m_pendingKeys.data(), m_pendingKeys.size() * sizeof(KeyboardEvent));
  m_pendingKeys.clear();
}

void LockScreen::tryFinishAnimatedUnlock() {
  if (!unlocking() || m_unlockFinishQueued) {
    return;
  }
  const bool complete = std::ranges::all_of(m_instances, [](const Instance& instance) {
    return instance.surface == nullptr || instance.surface->exitTransitionComplete();
  });
  if (!complete) {
    return;
  }

  m_unlockFinishQueued = true;
  DeferredCall::callLaterIfAlive(m_aliveGuard, [this] {
    if (unlocking()) {
      finishUnlock();
    }
  });
}

void LockScreen::cancelPendingAfterLocked() {
  m_afterLockedEpoch.advance();
  m_pendingAfterLocked = {};
  m_suspendTimeoutTimer.stop();
}

void LockScreen::dispatchPendingAfterLocked(bool timedOut) {
  if (m_pendingAfterLocked) {
    auto pending = std::move(m_pendingAfterLocked);
    m_pendingAfterLocked = {};
    m_suspendTimeoutTimer.stop();
    const auto epoch = m_afterLockedEpoch.ticket();
    DeferredCall::callLaterIfAlive(m_aliveGuard, [this, epoch, timedOut, pending = std::move(pending)] mutable {
      if (!m_afterLockedEpoch.current(epoch) || unlocking() || !isActive()) {
        return;
      }
      if (!timedOut && isActive() && !isReadyForSleep()) {
        m_pendingAfterLocked = std::move(pending);
        armSleepReadyTimeout();
        return;
      }
      pending();
    });
  }
}

void LockScreen::dropRemoteAfterLocked(std::string_view why) {
  if (std::exchange(m_remoteAfterLocked, nullptr)) {
    kLog.info("dropping the action that waited for the lock process to lock: {}", why);
  }
}

void LockScreen::runAfterSessionLocked(std::function<void()> fn) {
  if (fn == nullptr) {
    return;
  }
  if (remote()) {
    if (m_remote->locked()) {
      fn();
      return;
    }
    m_remoteAfterLocked = std::move(fn);
    if (!m_remote->active()) {
      m_remote->lock("user");
    }
    return;
  }
  cancelPendingAfterLocked();
  m_pendingAfterLocked = std::move(fn);
  if (tryFlushPendingAfterLocked()) {
    return;
  }
  if (isLockHeldOrQueued()) {
    if (m_lifecycle.locked()) {
      armSleepReadyTimeout();
    }
    return;
  }
  if (!lock()) {
    cancelPendingAfterLocked();
  }
}

void LockScreen::handleLocked(void* data, ext_session_lock_v1* /*lock*/) {
  auto* self = static_cast<LockScreen*>(data);
  // Ignore locked events after unlock()/handleFinished() tore down the lock object.
  // A late event would re-engage the locked state with no matching unlock hook.
  if (self->m_lock == nullptr) {
    return;
  }
  if (self->m_lifecycle.phase() == LockLifecycle::Phase::Cancelling) {
    self->endLock(LockLifecycle::Event::Locked);
    return;
  }
  if (!self->m_lifecycle.on(LockLifecycle::Event::Locked).accepted) {
    return;
  }
  // Idle status is empty; the surface renders the password hint itself.
  self->m_status.clear();
  self->m_accountNotice.clear();
  self->m_statusKind = StatusKind::Info;
  self->m_rejectedPasswords = 0;
  self->m_passwordPause.clear();
  if (self->passwordOnly()) {
    self->m_status = i18n::tr("lockscreen.password-required");
  }
  // A lock before sleep plays its greeting and the logo on wake instead (onSystemResumed).
  const bool sleeping = self->m_lifecycle.reason() == LockLifecycle::Relock::Sleep;
  const LockIntro intro = sleeping ? self->wakeIntro() : self->lockIntro();
  self->m_introWhenScreenOn = {};
  // Locked before our first frame: the compositor already blanked the screen, and the transition would show the
  // captured desktop again.
  if (std::ranges::any_of(self->m_instances, [](const Instance& instance) {
        return instance.surface != nullptr && !instance.surface->presentedOnce();
      })) {
    self->suppressEntryTransition();
  }
  for (auto& instance : self->m_instances) {
    instance.surface->setLockedState(true);
    instance.surface->setOnLogin([self] { self->tryAuthenticate(); });
    instance.surface->setOnFaceRequest([self] { self->requestFace(); });
    instance.surface->startEnterTransition();
  }
  if (intro.any() && !sleeping) {
    self->playIntroWhenSeen(intro);
  } else if (intro.any()) {
    // The frame left on screen at suspend is the first one seen on wake: keep what will play off it, so it starts when
    // the screen comes on rather than showing whole first.
    for (auto& instance : self->m_instances) {
      instance.surface->holdIntro(intro);
    }
  }

  self->waitForSaver();
  self->armSleepReadyTimeout();

  // A new lock: no glyph carries a scan or a verdict from the last one.
  self->m_faceActivity = BiometricActivity::Idle;
  self->m_fingerprintActivity = BiometricActivity::Idle;
  self->updatePromptOnSurfaces();
  self->updateIndicatorsOnSurfaces();
  // A new lock gets a fresh set of fingerprint tries; a wrong password within one lock does not.
  if (self->m_fingerprint != nullptr) {
    self->m_fingerprint->resetAttempts();
  }
  self->startFingerprint();
  if (self->m_face != nullptr) {
    self->m_face->resetAttempts();
  }
  self->startFace();
  self->syncPasswordRequirement();
  kLog.info("session is locked");
  if (self->m_onSessionLocked) {
    self->m_onSessionLocked();
  }
  self->handleSleepReady();
}

void LockScreen::handleFinished(void* data, ext_session_lock_v1* /*lock*/) {
  auto* self = static_cast<LockScreen*>(data);
  kLog.info("session lock finished by compositor");
  self->endLock(LockLifecycle::Event::Finished);
}

void LockScreen::syncInstances() {
  if (m_wayland == nullptr) {
    return;
  }

  const auto& outputs = m_wayland->outputs();

  std::erase_if(m_instances, [&](Instance& instance) {
    const auto it = std::ranges::find(outputs, instance.outputName, &WaylandOutput::name);
    const bool exists = it != outputs.end() && it->done && it->output != nullptr && it->hasUsableGeometry();
    if (!exists && instance.surface != nullptr && instance.surface->wlSurface() == m_pointerSurface) {
      m_pointerSurface = nullptr;
    }
    return !exists;
  });

  for (auto& instance : m_instances) {
    const auto it = std::ranges::find(outputs, instance.outputName, &WaylandOutput::name);
    if (it == outputs.end() || instance.surface == nullptr) {
      continue;
    }
    instance.surface->syncOutputScale(
        it->scale, it->configuredScaleNumerator > 0 ? static_cast<std::uint32_t>(it->configuredScaleNumerator) : 1U
    );
  }

  for (const auto& output : outputs) {
    if (!output.done || output.output == nullptr || !output.hasUsableGeometry()) {
      continue;
    }
    const bool exists = std::ranges::contains(m_instances, output.name, &Instance::outputName);
    if (!exists) {
      createInstance(output);
    }
  }

  applyOutputRestriction();
}

void LockScreen::armSurfaceCheck() {
  m_surfaceCheckTimer.start(std::chrono::seconds(1), [this] { checkSurfaces(); });
}

void LockScreen::checkSurfaces() {
  constexpr int kTries = 3;
  if (!m_lifecycle.active() || m_lifecycle.tearingDown() || !m_instances.empty() || !hasUsableOutput(*m_wayland)) {
    m_failedSurfaceChecks = 0;
    return;
  }
  try {
    syncInstances();
  } catch (const std::exception& e) {
    kLog.error("cannot make a lock surface: {}", e.what());
  }
  if (!m_instances.empty()) {
    m_failedSurfaceChecks = 0;
    updatePromptOnSurfaces();
    return;
  }
  if (++m_failedSurfaceChecks == kTries && m_onNoSurface) {
    m_onNoSurface();
    return;
  }
  armSurfaceCheck();
}

bool LockScreen::unlockFades() const {
  return m_configService != nullptr && ::unlockFades(lockscreenSettings(m_configService->config()));
}

bool LockScreen::shouldCaptureDesktop() const {
  if (m_configService == nullptr || m_wayland == nullptr || !m_wayland->hasScreencopy()) {
    return false;
  }
  const auto& lockscreen = lockscreenSettings(m_configService->config());
  return !m_transitionSuppressed && !lockscreen.transitions.empty();
}

bool LockScreen::allSurfacesReady() const {
  for (const auto& instance : m_instances) {
    if (instance.surface != nullptr && !instance.surface->readyForSleep()) {
      return false;
    }
  }

  // With all outputs disconnected, no surface can ever render, so allow pending
  // actions to run instead of waiting for the fallback timeout.
  return true;
}

void LockScreen::primeDesktopCaptures() {
  if (remote()) {
    m_remote->primeCapture();
    return;
  }
  if (m_configService != nullptr && !isLockScreenEnabled(m_configService->config())) {
    return;
  }
  if (isActive() || starting()) {
    return;
  }
  invalidateDesktopCaptures();
  if (m_compositorPlatform != nullptr && m_compositorPlatform->shouldSuppressLockTransition()) {
    return;
  }
  if (!shouldCaptureDesktop()) {
    return;
  }
  const auto epoch = m_desktopCaptureEpoch.ticket();
  if (captureDesktopSnapshots(screencopy::kBlockingCaptureTimeout) && m_desktopCaptureEpoch.current(epoch)) {
    m_desktopCapturesPrimed = true;
  }
}

void LockScreen::clearPrimedDesktopCaptures() {
  if (remote()) {
    m_remote->clearCapture();
    return;
  }
  invalidateDesktopCaptures();
}

void LockScreen::invalidateDesktopCaptures() {
  m_desktopCaptureEpoch.advance();
  m_desktopCapturesPrimed = false;
  m_desktopCaptures.clear();
}

bool LockScreen::captureDesktopSnapshots(std::chrono::milliseconds timeout) {
  if (m_wayland == nullptr) {
    return false;
  }

  const auto epoch = m_desktopCaptureEpoch.ticket();

  std::vector<WaylandOutput> targets;
  for (const auto& output : m_wayland->outputs()) {
    if (!output.done || output.output == nullptr || !output.hasUsableGeometry() || !isInteractiveOutput(output)) {
      continue;
    }
    targets.push_back(output);
  }

  if (targets.empty()) {
    return true;
  }

  const auto deadline = std::chrono::steady_clock::now() + timeout;
  ShellWaylandConnection captureWayland(ShellWaylandConnection::Purpose::Screencopy);
  std::string setupError;
  if (!captureWayland.connectUntil(deadline, m_wayland, setupError)) {
    kLog.warn("lockscreen desktop capture setup failed: {}", setupError);
    return true;
  }

  ScreencopyCapture capture(captureWayland);
  if (!capture.available()) {
    kLog.warn("lockscreen desktop capture requested but isolated screencopy is unavailable");
    return true;
  }

  for (const auto& target : targets) {
    if (!m_desktopCaptureEpoch.current(epoch)) {
      return false;
    }

    const auto& captureOutputs = captureWayland.outputs();
    const auto captureIt = std::ranges::find_if(captureOutputs, [&target](const WaylandOutput& candidate) {
      return candidate.name == target.name
          && (target.connectorName.empty() || candidate.connectorName == target.connectorName);
    });
    if (captureIt == captureOutputs.end() || captureIt->output == nullptr) {
      kLog.debug("skipping lockscreen desktop capture for disappeared output {}", target.connectorName);
      continue;
    }

    ScreencopyImage image;
    std::string error;
    const screencopy::CaptureOutputStatus captureStatus = screencopy::captureOutputBlocking(
        capture, captureWayland, captureIt->output, image, error, false, m_wayland, deadline
    );
    if (captureStatus != screencopy::CaptureOutputStatus::Success) {
      if (!m_desktopCaptureEpoch.current(epoch)) {
        return false;
      }
      kLog.warn("lockscreen desktop capture failed for {}: {}", target.connectorName, error);
      if (captureStatus == screencopy::CaptureOutputStatus::EventLoopFailed) {
        break;
      }
      continue;
    }

    if (!m_desktopCaptureEpoch.current(epoch)) {
      return false;
    }

    const auto& outputs = m_wayland->outputs();
    const auto currentIt = std::ranges::find(outputs, target.name, &WaylandOutput::name);
    if (currentIt == outputs.end()
        || !currentIt->done
        || currentIt->output != target.output
        || currentIt->connectorName != target.connectorName
        || currentIt->width != target.width
        || currentIt->height != target.height
        || currentIt->effectiveLogicalWidth() != target.effectiveLogicalWidth()
        || currentIt->effectiveLogicalHeight() != target.effectiveLogicalHeight()
        || currentIt->scale != target.scale
        || currentIt->configuredScaleNumerator != target.configuredScaleNumerator
        || currentIt->transform != target.transform
        || !currentIt->hasUsableGeometry()
        || !isInteractiveOutput(*currentIt)) {
      kLog.debug("discarding lockscreen desktop capture for changed output {}", target.connectorName);
      continue;
    }

    if (!screencopy::orientCaptureNative(image, *m_wayland, currentIt->output)) {
      kLog.warn("lockscreen desktop capture orientation failed for {}", target.connectorName);
      continue;
    }
    if (!m_desktopCaptureEpoch.current(epoch)) {
      return false;
    }
    m_desktopCaptures[currentIt->output] = std::move(image);
  }
  return m_desktopCaptureEpoch.current(epoch);
}

void LockScreen::chooseTransition() {
  m_activeTransition.reset();
  m_transitionParams = {};
  if (m_transitionSuppressed) {
    return;
  }
  if (m_configService == nullptr || m_wayland == nullptr || !m_wayland->hasScreencopy()) {
    return;
  }

  const auto& config = lockscreenSettings(m_configService->config());
  if (config.transitions.empty()) {
    return;
  }

  const auto index = std::min(
      config.transitions.size() - 1,
      static_cast<std::size_t>(std::floor(Random::randomFloat(0.0F, static_cast<float>(config.transitions.size()))))
  );
  m_activeTransition = config.transitions[index];
  m_transitionParams.smoothness = kLockTransitionEdgeSmoothness;

  switch (*m_activeTransition) {
  case LockscreenTransition::Wipe:
    m_transitionParams.direction = std::floor(Random::randomFloat(0.0F, 4.0F));
    break;
  case LockscreenTransition::Disc:
    m_transitionParams.centerX = Random::randomFloat(0.2F, 0.8F);
    m_transitionParams.centerY = Random::randomFloat(0.2F, 0.8F);
    break;
  case LockscreenTransition::Stripes:
    m_transitionParams.stripeCount = std::round(Random::randomFloat(4.0F, 24.0F));
    m_transitionParams.angle = Random::randomFloat(0.0F, 360.0F);
    break;
  case LockscreenTransition::Honeycomb:
    m_transitionParams.cellSize = Random::randomFloat(0.02F, 0.06F);
    m_transitionParams.centerX = Random::randomFloat(0.2F, 0.8F);
    m_transitionParams.centerY = Random::randomFloat(0.2F, 0.8F);
    break;
  case LockscreenTransition::Vortex:
    m_transitionParams.centerX = Random::randomFloat(0.2F, 0.8F);
    m_transitionParams.centerY = Random::randomFloat(0.2F, 0.8F);
    break;
  case LockscreenTransition::Pixel:
    m_transitionParams.cellSize = Random::randomFloat(0.02F, 0.05F);
    m_transitionParams.centerX = Random::randomFloat(0.2F, 0.8F);
    m_transitionParams.centerY = Random::randomFloat(0.2F, 0.8F);
    break;
  case LockscreenTransition::Diamond:
    m_transitionParams.cellSize = Random::randomFloat(0.0345F, 0.069F);
    m_transitionParams.centerX = Random::randomFloat(0.2F, 0.8F);
    m_transitionParams.centerY = Random::randomFloat(0.2F, 0.8F);
    break;
  case LockscreenTransition::Golden:
    m_transitionParams.centerX = Random::randomFloat(0.2F, 0.8F);
    m_transitionParams.centerY = Random::randomFloat(0.2F, 0.8F);
    m_transitionParams.angle = Random::randomFloat(0.0F, 360.0F);
    break;
  case LockscreenTransition::Melt:
    m_transitionParams.angle = Random::randomFloat(0.0F, 360.0F);
    break;
  case LockscreenTransition::Fade:
  case LockscreenTransition::Zoom:
    break;
  }
}

void LockScreen::applyLockscreenStyle(LockSurface& surface) const {
  if (m_configService == nullptr) {
    return;
  }
  const auto& lockscreen = lockscreenSettings(m_configService->config());
  surface.setBackgroundStyle(lockscreen.blurIntensity, lockscreen.tintIntensity);
}

bool LockScreen::isInteractiveOutput(const WaylandOutput&) const {
  return true;
}

void LockScreen::applyOutputRestriction() {
  for (auto& instance : m_instances) {
    if (instance.surface == nullptr) {
      continue;
    }

    const WaylandOutput* output = nullptr;
    if (m_wayland != nullptr) {
      for (const auto& candidate : m_wayland->outputs()) {
        if (candidate.output == instance.output || candidate.connectorName == instance.connectorName) {
          output = &candidate;
          break;
        }
      }
    }

    const bool interactive = output != nullptr ? isInteractiveOutput(*output) : true;
    instance.surface->setBlackout(!interactive);
  }
  requestLayout();
}

LockCards::Data LockScreen::previewCards(const LockscreenConfig& lock) const {
  LockCards::Data data = collectLockCards(m_mpris, m_link, m_notices);
  data.charging = m_statusIsland.chargingText;
  fillLockWidgetData(data, lock, m_weather, m_statusIsland);
  data.preview = true;
  return data;
}

std::string LockScreen::wallpaperPathForOutput(const std::string& connectorName) const {
  if (m_configService == nullptr) {
    return {};
  }
  const auto& config = m_configService->config();
  const LockscreenConfig& lock = lockscreenSettings(config);
  if (const auto it = lock.wallpaperOutputs.find(connectorName);
      it != lock.wallpaperOutputs.end() && !it->second.empty() && it->second != lock_wallpaper::kDesktop) {
    return it->second;
  }
  const bool desktop = lock.wallpaperOutputs.contains(connectorName)
      && lock.wallpaperOutputs.at(connectorName) == lock_wallpaper::kDesktop;
  const std::string& customWallpaper = lock.wallpaper;
  if (!customWallpaper.empty() && !desktop) {
    return customWallpaper;
  }
  if (!wallpaperSettings(config).enabled) {
    return {};
  }
  return wallpaperChoices(*m_configService).getWallpaperPath(connectorName);
}

void LockScreen::applyWallpaperPath(LockSurface& surface, const std::string& connectorName) const {
  const std::string path = wallpaperPathForOutput(connectorName);
  surface.setLiveWallpaper(!lock_wallpaper::liveType(path).empty());
  if (lock_wallpaper::liveType(path).empty()) {
    surface.setWallpaperPath(wallpaper_library::themed(path, isLightPalette()));
    return;
  }
  // The helper draws a live wallpaper above this one; until its first frame the desktop look shows.
  const auto& config = m_configService->config();
  surface.setWallpaperPath(
      wallpaperSettings(config).enabled
          ? wallpaper_library::themed(wallpaperChoices(*m_configService).getWallpaperPath(connectorName), isLightPalette())
          : std::string{}
  );
}

void LockScreen::applyWallpaperStyleToSurfaces() {
  if (!isActive() || m_configService == nullptr) {
    return;
  }
  const auto& wallpaperConfig = wallpaperSettings(m_configService->config());
  const WallpaperFillMode fillMode = wallpaperConfig.fillMode;
  const Color fillColor = resolveWallpaperFillColor(wallpaperConfig);
  for (auto& instance : m_instances) {
    if (instance.surface == nullptr || instance.surface->isBlackout()) {
      continue;
    }
    applyWallpaperPath(*instance.surface, instance.connectorName);
    instance.surface->setWallpaperFillMode(fillMode);
    instance.surface->setWallpaperCoverage(
        wallpaperTextureCoverage(m_wayland->outputs(), instance.outputName, fillMode)
    );
    instance.surface->setWallpaperSpan(
        fillMode == WallpaperFillMode::Span ? computeWallpaperSpanParams(m_wayland->outputs(), instance.outputName)
                                            : WallpaperSpanParams{}
    );
    instance.surface->setWallpaperFillColor(fillColor);
  }
  applyLivePace();
}

void LockScreen::createInstance(const WaylandOutput& output) {
  if (m_lock == nullptr) {
    // No lock object to attach a surface to; building one anyway would also use up this output's desktop capture.
    return;
  }
  auto surface = std::make_unique<LockSurface>(*m_wayland, m_configService);
  surface->setOwner();
  surface->setRenderContext(m_renderContext);
  surface->setTextureCache(m_textureCache);
  surface->setPlain(m_plain);
  surface->setLockedState(m_lifecycle.locked());
  applyLockscreenStyle(*surface);
  surface->setOutputKey(desktop_widgets::outputKey(output));
  if (m_configService != nullptr) {
    applyWallpaperPath(*surface, output.connectorName);
    const WallpaperFillMode fillMode = wallpaperSettings(m_configService->config()).fillMode;
    surface->setWallpaperFillMode(fillMode);
    surface->setWallpaperCoverage(wallpaperTextureCoverage(m_wayland->outputs(), output.name, fillMode));
    surface->setWallpaperSpan(
        fillMode == WallpaperFillMode::Span ? computeWallpaperSpanParams(m_wayland->outputs(), output.name)
                                            : WallpaperSpanParams{}
    );
    surface->setWallpaperFillColor(resolveWallpaperFillColor(wallpaperSettings(m_configService->config())));
  }
  if (auto captureIt = m_desktopCaptures.find(output.output); captureIt != m_desktopCaptures.end()) {
    surface->setDesktopCapture(std::move(captureIt->second));
    m_desktopCaptures.erase(captureIt);
  }
  const std::optional<LockscreenTransitionKind> transition =
      m_activeTransition.has_value() ? std::optional{renderTransitionKind(*m_activeTransition)} : std::nullopt;
  surface->configureTransition(transition, m_transitionParams);
  surface->setSleepReadyCallback([this] { handleSleepReady(); });
  surface->setTransitionCallback([this] { handleTransitionStateChanged(); });
  surface->setOnLogin([this] { tryAuthenticate(); });
  surface->setOnFaceRequest([this] { requestFace(); });
  surface->setOnDeclineCall([this](const std::string& deviceId) { m_pendingDecline = deviceId; });
  surface->setOnScreenKey([this](const KeyboardEvent& event) { typeOnScreen(event); });
  surface->setOnCycleLayout([this] { cycleKeyboardLayout(); });
  surface->setOnPasswordChanged([this](const std::string& value) { handlePasswordEdited(value); });
  surface->setLoginBoxServices(m_sessionActions, m_mpris, m_weather, m_httpClient);
  surface->setPhoneServices(m_link);
  surface->setPeople(m_people);
  surface->setNoticeProvider(m_notices);
  surface->setTimers(m_timers);
  surface->setFileWatcher(m_files);
  surface->setOpenPlayer(m_openPlayer);
  surface->setPromptState(m_user, m_password.text(), m_status, m_statusKind != StatusKind::Info, m_authenticating);
  applyIndicatorsToSurface(*surface);

  surface->setBlackout(!isInteractiveOutput(output));

  if (!surface->initialize(m_lock, output.output, output.scale)) {
    kLog.warn("failed to create lock surface for output {}", output.name);
    return;
  }

  m_instances.push_back(
      Instance{
          .outputName = output.name,
          .output = output.output,
          .connectorName = output.connectorName,
          .surface = std::move(surface),
      }
  );
  applyLivePace();
}

void LockScreen::notifyLockAborted() {
  m_transitionSuppressed = false;
  cancelOutputPowerOff();
  if (m_onLockAborted) {
    m_onLockAborted();
  }
}

void LockScreen::abortLockStart() {
  cancelPendingAfterLocked();
  cancelOutputPowerOff();
  m_activeTransition.reset();
  invalidateDesktopCaptures();
  resetGracePeriod();
  (void)m_lifecycle.on(LockLifecycle::Event::Fail);
}

void LockScreen::clearInstances() { m_instances.clear(); }

bool LockScreen::hasUnlockMethod() const {
  return (m_face != nullptr && faceEnabled() && m_face->available())
      || (m_fingerprint != nullptr && fingerprintEnabled() && m_fingerprint->available());
}

void LockScreen::updatePromptOnSurfaces() {
  m_biometricsSeen = m_biometricsSeen
      || (m_face != nullptr && m_face->available())
      || (m_fingerprint != nullptr && m_fingerprint->available());
  const auto reason = passwordReason();
  // A reader that is set up and off keeps its line under the field; only a phone lock explains itself without it.
  const auto* lock = m_configService != nullptr ? &lockscreenSettings(m_configService->config()) : nullptr;
  const bool faceSetUp =
      m_face != nullptr && !passwordOnly() && (lock == nullptr || lock->face) && m_face->available();
  const bool fingerprintSetUp = m_fingerprint != nullptr && !passwordOnly() && (lock == nullptr || lock->fingerprint);
  const LockSurface::AuthExtras extras{
      // Without a reader, an age or attempts limit changes nothing for the user.
      .passwordReason = m_biometricsSeen || reason >= PasswordRequirement::Reason::LockDown
          ? reason
          : PasswordRequirement::Reason::None,
      .prompt = m_pamPrompt.has_value() ? m_pamPrompt->text : std::string{},
      // The shake belongs to the password error that set it, not to a later status or the next lock.
      .rejected = m_statusKind == StatusKind::PasswordError && m_lastRejected,
      .face = faceSetUp && here() && !m_pamPrompt.has_value() && biometricsAllowed() && !m_face->exhausted()
          && !m_face->unavailable(),
      .faceOnRequest = faceOnRequest(),
      .fingerprint =
          fingerprintSetUp && here() && !m_pamPrompt.has_value() && biometricsAllowed() && m_fingerprint->available(),
      // Off for the rest of this lock: the line under the field says so until the next lock, not only once.
      .faceExhausted = faceSetUp && m_face->exhausted(),
      .faceUnavailable = faceSetUp && m_face->unavailable(),
      .fingerprintLockedOut = fingerprintSetUp && m_fingerprint->lockedOut(),
      .fingerprintBusy = fingerprintSetUp && m_fingerprint->busy(),
      .fingerprintPaused = fingerprintSetUp && m_fingerprint->paused(),
      .accountNotice = m_accountNotice,
      .faceActivity = m_faceActivity,
      .fingerprintActivity = m_fingerprintActivity,
      .faceMisses = m_faceMisses,
      .fingerprintMisses = m_fingerprintMisses,
  };
  for (auto& instance : m_instances) {
    instance.surface->setPromptState(m_user, m_password.text(), m_status, m_statusKind != StatusKind::Info, m_authenticating);
    instance.surface->setAuthExtras(extras);
    instance.surface->setStatus(m_statusIsland);
    instance.surface->setClockGradient(m_clockGradientFrom, m_clockGradientTo);
  }
}

void LockScreen::applyIndicatorsToSurface(LockSurface& surface) const {
  const bool capsLock = m_wayland != nullptr && m_wayland->keyboardLockKeysState().capsLock;
  bool hasMultipleLayouts = false;
  bool switchable = false;
  std::string layoutLabel;
  if (m_compositorPlatform != nullptr) {
    hasMultipleLayouts = m_compositorPlatform->keyboardLayoutNames().size() > 1;
    switchable = m_compositorPlatform->hasKeyboardLayoutBackend();
    const std::string layoutName = m_compositorPlatform->currentKeyboardLayoutName();
    layoutLabel = formatKeyboardLayoutLabel(layoutName, KeyboardLayoutDisplayMode::Short);
  }
  surface.setKeyboardIndicators(capsLock, hasMultipleLayouts, switchable, std::move(layoutLabel));
  surface.setKeyNotice(m_keyNotice);
}

void LockScreen::updateIndicatorsOnSurfaces() {
  for (auto& instance : m_instances) {
    if (instance.surface != nullptr) {
      applyIndicatorsToSurface(*instance.surface);
    }
  }
}

void LockScreen::cycleKeyboardLayout() {
  if (m_compositorPlatform == nullptr || !m_compositorPlatform->cycleKeyboardLayout()) {
    return;
  }
  updateIndicatorsOnSurfaces();
}

void LockScreen::onLockKeysChanged() {
  if (!isActive()) {
    return;
  }
  updateIndicatorsOnSurfaces();
}

void LockScreen::onAccessibilityToggled(std::uint32_t feature, bool enabled) {
  if (remote() || !isActive()) {
    return;
  }
  m_keyNotice = accessibilityNotice(feature, enabled);
  updateIndicatorsOnSurfaces();
}

void LockScreen::onKeyboardLayoutChanged() {
  if (!isActive()) {
    return;
  }
  updateIndicatorsOnSurfaces();
}

void LockScreen::acceptBiometric() {
  // The same gate as a password result: a match queued before a password check, or one for a lock that is not
  // (or no longer) up, unlocks nothing.
  if (!here() || !biometricsAllowed() || m_authenticating || m_pamPrompt.has_value() || !m_lifecycle.locked() || unlocking()) {
    return;
  }
  m_status = i18n::tr("lockscreen.unlocked");
  m_statusKind = StatusKind::Info;
  updatePromptOnSurfaces();
  unlock();
}

void LockScreen::invalidatePendingAuthentication() {
  m_authRequest.cancel();
  m_authenticating = false;
  if (m_pamPrompt.has_value()) {
    m_pamPrompt->channel->cancel();
    m_pamPrompt.reset();
  }
}

void LockScreen::handlePasswordEdited(const std::string& value) {
  if (m_authenticating) {
    m_password.clear();
    m_password = security::SecureBuffer(std::string_view(value));
    updatePromptOnSurfaces();
    return;
  }
  if (m_password.text() == value && m_status.empty() && m_statusKind == StatusKind::Info) {
    return;
  }
  m_password.clear();
  m_password = security::SecureBuffer(std::string_view(value));
  m_status.clear();
  m_statusKind = StatusKind::Info;
  updatePromptOnSurfaces();
}

void LockScreen::tryAuthenticate() {
  if (m_authenticating || !m_lifecycle.locked() || unlocking()) {
    return;
  }
  if (m_pamPrompt.has_value()) {
    answerPamPrompt();
    return;
  }
  const bool allowEmptyPassword =
      m_configService != nullptr && lockscreenSettings(m_configService->config()).allowEmptyPassword;
  if (m_password.empty() && !allowEmptyPassword && m_face != nullptr && faceEnabled() && faceOnRequest()
      && m_face->available()) {
    requestFace();
    return;
  }
  if (m_password.empty() && !allowEmptyPassword) {
    return;
  }
  if (const auto left = m_passwordPause.left(std::chrono::milliseconds(bootTimeMillis())); left.count() > 0) {
    m_password.clear();
    const auto minutes = std::chrono::ceil<std::chrono::minutes>(left);
    m_status = left < std::chrono::minutes(1) ? i18n::trp("lockscreen.try-again-seconds", static_cast<long>(left.count()))
                                              : i18n::trp("lockscreen.try-again-minutes", static_cast<long>(minutes.count()));
    m_statusKind = StatusKind::PasswordError;
    updatePromptOnSurfaces();
    return;
  }

  // The wrong-password line offers the sensor only if it was listening when the password went in.
  m_fingerprintListened = m_fingerprint != nullptr && fingerprintEnabled() && m_fingerprint->available();
  m_accountNotice.clear();
  stopFingerprint();
  stopFace();
  if (m_wayland != nullptr) {
    m_wayland->stopKeyRepeat();
  }

  // Shared: the pool takes copyable work; the last holder wipes it.
  const auto password = std::make_shared<security::SecureBuffer>(std::move(m_password));

  const auto request = m_authRequest.begin();
  m_authenticating = true;
  m_status = i18n::tr("lockscreen.authenticating");
  m_statusKind = StatusKind::Info;
  updatePromptOnSurfaces();

  const PamAuthenticator authenticator = m_authenticator;
  // The andromeda-lock stack checks the password only: the lock screen runs fingerprint itself over fprintd D-Bus, and
  // the helper keeps a pam_fprintd that the system's own stack brings along from listening (fingerprint_hold.h).
  const std::string pamService(kLockPamService);
  const std::string pamLanguage(i18n::Service::instance().language());
  const std::string pamStartFailure = i18n::tr("auth.pam.start-failed");
  expired_password::Texts expiredTexts{
      .notice = i18n::tr("lockscreen.expired.notice"),
      .next = i18n::tr("lockscreen.expired.new"),
      .repeat = i18n::tr("lockscreen.expired.repeat"),
      .mismatch = i18n::tr("lockscreen.expired.mismatch"),
      .failed = i18n::tr("lockscreen.expired.failed"),
  };
  // The thread never touches `this`; the result hops back to the main loop and is dropped if the lock screen is gone.
  const std::weak_ptr<void> guard = m_aliveGuard;
  BlockingPool::instance().run([this, guard, request, password, authenticator, pamService, pamLanguage,
               pamStartFailure, expiredTexts = std::move(expiredTexts)] mutable {
    nameThisThread("dsk-pam");
    const auto channel = std::make_shared<PamPromptChannel>();
    const PamAuthenticator::Ask ask = [this, guard, request, channel](const PamAuthenticator::Prompt& prompt) {
      DeferredCall::callLaterIfAlive(guard, [this, request, prompt, channel] { showPamPrompt(request, prompt, channel); });
      return channel->wait(kPamPromptTimeout);
    };
    auto result = authenticator.authenticateCurrentUser(
        password->text(), pamService, pamLanguage, pamStartFailure, std::chrono::seconds(60), ask
    );
    if (result.expired) {
      result = expired_password::renew(
          *password, ask,
          [](std::string& current, std::string& next) {
            return password_change::change(current, next, security::changeLoginKeyringPassword);
          },
          expiredTexts
      );
    }
    password->clear();
    DeferredCall::callLaterIfAlive(guard, [this, request, result] { handleAuthResult(request, result); });
  });
}

void LockScreen::handleAuthResult(LatestRequest::Ticket request, const PamAuthenticator::Result& result) {
  if (!m_authRequest.current(request) || !m_lifecycle.locked()) {
    return;
  }

  m_authenticating = false;
  m_pamPrompt.reset();

  if (result.cancelled) {
    m_password.clear();
    m_status.clear();
    m_statusKind = StatusKind::Info;
    updatePromptOnSurfaces();
    startFingerprint();
    if (m_face != nullptr && faceEnabled() && !faceOnRequest()) {
      m_face->resume();
    }
    return;
  }

  if (result.success) {
    m_status = i18n::tr("lockscreen.unlocked");
    m_statusKind = StatusKind::Info;
    m_passwordRequirement.passwordAccepted(bootTimeMillis());
    savePasswordRequirement(m_passwordRequirement);
    updatePromptOnSurfaces();
    unlock();
    return;
  }

  if (result.rejected) {
    // A faillock lockout rejects even the right password; PAM's notice says so and for how long, and it stays under
    // the field until the next attempt.
    const bool sensor = m_fingerprintListened && m_fingerprint != nullptr && !m_fingerprint->lockedOut();
    // The last one PAM still checks: from the next on its lockout notice takes the line.
    const bool forgotten = m_rejectedPasswords + 1 >= kMaxRejectedPasswords;
    m_status = !result.message.empty() ? result.message
        : forgotten                    ? i18n::tr("lockscreen.wrong-password-forgotten")
        : sensor                       ? i18n::tr("lockscreen.wrong-password-or-sensor")
                                       : i18n::tr("lockscreen.wrong-password");
    m_accountNotice = result.message;
  } else if (result.expired) {
    // The password was right; passwd's own reason says why it is still the old one.
    m_status = result.message;
  } else {
    m_status = i18n::tr(
        "lockscreen.pam-error", "message",
        result.message.empty() ? i18n::tr("lockscreen.authentication-failed") : result.message
    );
  }
  m_statusKind = StatusKind::PasswordError;
  m_lastRejected = result.rejected;
  if (result.rejected) {
    m_rejectedAt.push_back(wallClockMillis());
    if (++m_rejectedPasswords == kMaxRejectedPasswords) {
      kLog.info("{} wrong passwords", m_rejectedPasswords);
      requirePassword(PasswordRequirement::Reason::Attempts);
    } else if (m_rejectedPasswords > kMaxRejectedPasswords && result.message.empty()) {
      kLog.warn("pam_faillock does not limit wrong passwords; the lock screen does");
      m_passwordPause.rejected(
          std::chrono::milliseconds(bootTimeMillis()), m_rejectedPasswords - kMaxRejectedPasswords
      );
    }
  }
  updatePromptOnSurfaces();
  startFingerprint();
  if (m_face != nullptr && faceEnabled() && !faceOnRequest()) {
    m_face->resume();
  }
}

void LockScreen::showPamPrompt(
    LatestRequest::Ticket request, const PamAuthenticator::Prompt& prompt, std::shared_ptr<PamPromptChannel> channel
) {
  if (!m_authRequest.current(request) || !m_lifecycle.locked() || unlocking()) {
    channel->cancel();
    return;
  }
  m_authenticating = false;
  std::string text = prompt.text;
  text.resize(text.find_last_not_of(" :\t\n") + 1);
  m_pamPrompt = PamPrompt{.text = std::move(text), .channel = std::move(channel)};
  m_password.clear();
  m_status = prompt.notice;
  m_statusKind = prompt.noticeError ? StatusKind::PasswordError : StatusKind::Info;
  m_lastRejected = false;
  updatePromptOnSurfaces();
}

void LockScreen::answerPamPrompt() {
  const auto channel = std::move(m_pamPrompt->channel);
  m_pamPrompt.reset();
  m_authenticating = true;
  m_status = i18n::tr("lockscreen.authenticating");
  m_statusKind = StatusKind::Info;
  // An empty answer goes through: a second factor may be optional.
  channel->answer(std::exchange(m_password, {}));
  updatePromptOnSurfaces();
}

void LockScreen::startFingerprint() {
  if (m_fingerprint != nullptr && fingerprintEnabled()) {
    m_fingerprint->start();
  }
}

void LockScreen::stopFingerprint() {
  if (m_fingerprint != nullptr) {
    m_fingerprint->stop();
  }
}

bool LockScreen::fingerprintEnabled() const {
  return here()
      && biometricsAllowed()
      && (m_configService == nullptr || lockscreenSettings(m_configService->config()).fingerprint);
}

bool LockScreen::faceEnabled() const {
  return here()
      && biometricsAllowed()
      && (m_configService == nullptr || lockscreenSettings(m_configService->config()).face);
}

bool LockScreen::faceOnRequest() const {
  return m_configService == nullptr || lockscreenSettings(m_configService->config()).faceOnRequest;
}

// On request, locking only arms the mode: the camera stays off until requestFace().
void LockScreen::startFace() {
  if (m_face != nullptr && faceEnabled()) {
    m_face->setOnRequest(faceOnRequest());
    if (faceOnRequest()) {
      m_face->probe();
    } else {
      m_face->start();
    }
  }
}

void LockScreen::requestFace() {
  if (m_face != nullptr && faceEnabled() && m_lifecycle.locked() && !unlocking() && !m_authenticating
      && !m_pamPrompt.has_value()) {
    m_face->setOnRequest(faceOnRequest());
    m_face->request();
  }
}

void LockScreen::stopFace() {
  if (m_face != nullptr) {
    m_face->stop();
  }
}

void LockScreen::handleBiometricActivity(bool face, BiometricActivity activity) {
  (face ? m_faceActivity : m_fingerprintActivity) = activity;
  if (activity == BiometricActivity::Miss) {
    ++(face ? m_faceMisses : m_fingerprintMisses);
  }
  // A camera may look for a face all the time; a finger or a judged face is somebody.
  if (m_lifecycle.locked()
      && (activity == BiometricActivity::Miss || (!face && activity == BiometricActivity::Active))) {
    (void)wakeSaver();
  }
  if (isActive()) {
    updatePromptOnSurfaces();
  }
}

void LockScreen::handleBiometricStatus(const std::string& message, bool isError) {
  if (!isActive()) {
    return;
  }
  // Don't clobber a password the user is typing.
  if (!m_password.empty()) {
    kLog.debug("status hidden while typing: {}", message);
    return;
  }
  // A hint or a cleared status (device ready, unavailable) keeps a password failure on screen.
  if (!isError && m_statusKind == StatusKind::PasswordError) {
    kLog.debug("status hidden behind the password result: {}", message);
    return;
  }
  // Empty message means verification disarmed; fall back to the idle prompt (rendered by the surface).
  m_status = message.empty() ? std::string{} : message;
  m_statusKind = isError ? StatusKind::BiometricError : StatusKind::Info;
  updatePromptOnSurfaces();
}

