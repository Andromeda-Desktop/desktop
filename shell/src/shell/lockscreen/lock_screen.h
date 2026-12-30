#pragma once

#include "auth/biometric_activity.h"
#include "auth/pam_authenticator.h"
#include "auth/pam_prompt_channel.h"
#include "compositors/screencopy_capture.h"
#include "core/latest_request.h"
#include "core/timer_manager.h"
#include "lock_notice/lock_timers.h"
#include "security/secure_buffer.h"
#include "shell/auth/auth_column.h"
#include "shell/lockscreen/lock_cards.h"
#include "shell/lockscreen/lock_intro.h"
#include "shell/lockscreen/lock_lifecycle.h"
#include "shell/lockscreen/lockscreen_transition.h"
#include "shell/lockscreen/password_pause.h"
#include "shell/lockscreen/password_requirement.h"
#include "wallpaper/live_pace.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

struct ScreencopyImage;

struct KeyboardEvent;
struct PointerEvent;
struct TouchEvent;
struct WaylandOutput;
struct ext_session_lock_v1;
struct wl_surface;
struct wl_output;
class ConfigService;

class CompositorPlatform;
class FaceAuthenticator;
class FileWatcher;
class FingerprintAuthenticator;
class HttpClient;
class LockSurface;
class LinkPhoneState;
class LockClient;
class MprisService;
class PeopleService;
class RenderContext;
class SessionActionRunner;
class SharedTextureCache;
class SystemBus;
class ShellWaylandConnection;
class WeatherService;
struct LockscreenConfig;
enum class LockscreenTransition : std::uint8_t;

class LockScreen {
public:
  LockScreen();
  ~LockScreen();

  bool initialize(
      ShellWaylandConnection& wayland, RenderContext* renderContext, ConfigService* configService,
      SharedTextureCache* textureCache, SystemBus* systemBus, CompositorPlatform* compositorPlatform
  );
  void setSessionHooks(
      std::function<void()> onLocked, std::function<void()> onUnlocked, std::function<void()> onLockAborted,
      std::function<void()> onReadyForSleep
  );
  void setLoginBoxServices(
      SessionActionRunner* sessionActions, MprisService* mpris, const WeatherService* weather, HttpClient* httpClient
  );
  void setPhoneServices(LinkPhoneState* link);
  // Switch user; call it again when the service's list changes.
  void setPeople(PeopleService* people);
  // While the client delegates, the lock process (`noctalia lock`) owns the lock: lock(), state, captures and output
  // power-off go to it, and the session hooks fire from its state. Without the process (and no lock it left held), or
  // while this instance has its own lock pending or held, everything stays in process.
  void setRemote(LockClient* client);
  [[nodiscard]] bool remote() const noexcept;
  // After crashes (lock_recovery.h): no account picture, and a card that says why the lock screen looks simple.
  void setPlain(bool plain) { m_plain = plain; }
  void setNoticeProvider(LockNoticeProvider notices);
  // Call requestUpdate() when the list changes.
  void setTimers(LockTimers timers);
  // For the lock process: surfaces made after this wait on `files` for a depth mask that is not there yet.
  void setFileWatcher(FileWatcher* files) { m_files = files; }
  void setOpenPlayer(LockOpenPlayer openPlayer);
  // An output is there and no lock surface can be made for any, try after try: only the compositor's blank shows.
  void setNoSurfaceCallback(std::function<void()> callback) { m_onNoSurface = std::move(callback); }
  // Wall-clock ms of each rejected password since the last unlock; clears it.
  [[nodiscard]] std::vector<std::int64_t> takeRejectedWhileLocked() { return std::exchange(m_rejectedAt, {}); }
  // relock: the compositor already holds the secure blank, so the lock runs even with the lock screen turned off.
  bool lock(bool relock = false) { return startLock(LockLifecycle::Relock::Plain, relock); }
  // Lock from the paired phone (Link): password only, no grace, until the next unlock.
  bool lockFromPhone(bool relock = false);
  // The user's own "lock down": no grace, and face and fingerprint stay off until a password unlock.
  bool lockDown();
  // Lock for a suspend: no grace, also when the lock is queued behind an unlock.
  bool lockForSleep(bool relock = false);
  // Somebody else gets the screen (switch user): no grace, and the lock runs even with the lock screen turned off.
  bool lockForSwitch();
  // Whether somebody else is at the screen: face and fingerprint are off then, and a password check ends. Otherwise the
  // reader would open this session for a finger or a face that is there for theirs.
  void setAway(bool away);
  // Battery and network for the status island; the keyboard layout comes from the surface indicators.
  void setStatus(AuthColumn::Status status);
  // Gradient clock colors from the resolved palette, packed 0xRRGGBBAA.
  void setClockGradient(std::uint32_t from, std::uint32_t to);
  void primeDesktopCaptures();
  void clearPrimedDesktopCaptures();
  void unlock();
  void onOutputChange();
  void onFontChanged();
  void onThemeChanged();
  void onGpuResourcesInvalidated();
  void prepareForGraphicsReset() noexcept;
  void onWallpaperChanged();
  // A depth mask may have been made for a wallpaper on screen.
  void onDepthMasksChanged();
  void onConfigChanged();
  void onLockKeysChanged();
  // A key gesture turned an accessibility feature on or off; the lock screen says so under the password field.
  void onAccessibilityToggled(std::uint32_t feature, bool enabled);
  void onKeyboardLayoutChanged();
  void requestLayout();
  void requestUpdate();
  /// After suspend/resume, discard pending callbacks on active lock surfaces
  /// while preserving queued work, then request an immediate redraw.
  void forceRepaintAfterResume();
  /// After suspend/resume, revoke the passwordless grace period as a safety net;
  /// the boottime expiry check alone would also have expired it by then.
  void onSystemResumed();
  // The session goes to sleep (true) or resumes (false): the face and finger readers pause.
  void onSessionSleep(bool sleeping);
  void onPointerEvent(const PointerEvent& event);
  // True on Down: the on-screen keyboard keeps this finger.
  bool onTouchEvent(const TouchEvent& event);
  void onKeyboardEvent(const KeyboardEvent& event);
  // The screensaver is over the lock screen.
  [[nodiscard]] bool saverShown() const noexcept;
  [[nodiscard]] bool isActive() const noexcept;
  // The session is locked or a lock is on its way (also a relock queued behind an unlock). When false, lock()
  // starts a lock or queues one behind the running teardown.
  [[nodiscard]] bool isLockHeldOrQueued() const noexcept;
  // This instance runs an exit transition or a cancelled request: for a suspend the session is not locked.
  [[nodiscard]] bool isTearingDown() const noexcept { return !remote() && m_lifecycle.tearingDown(); }
  // Palette colours of the gradient clock style (packed 0xRRGGBBAA).
  [[nodiscard]] std::pair<std::uint32_t, std::uint32_t> clockGradient() const noexcept {
    return {m_clockGradientFrom, m_clockGradientTo};
  }
  [[nodiscard]] std::string wallpaperPathForOutput(const std::string& connectorName) const;
  // An enrolled face or finger can unlock: the lock then shows their hint line.
  [[nodiscard]] bool hasUnlockMethod() const;
  // Live card and widget data for the editor preview, with `lock` as the widget and bottom slot choice.
  [[nodiscard]] LockCards::Data previewCards(const LockscreenConfig& lock) const;
  [[nodiscard]] bool isSessionLocked() const noexcept;
  [[nodiscard]] bool isReadyForSleep() const;
  /// Revoke passwordless unlock and wait for an uncovered lock frame before sleep.
  void prepareForSleep();
  /// Finish entry and acknowledge the safe lock buffers before powering off.
  /// Calls `done(false)` if cancelled or no safe frame arrives before the deadline.
  void prepareForOutputPowerOff(std::function<void(bool)> done);
  void cancelOutputPowerOff();
  void onOutputPowerChanged();
  void setLiveConditions(const LiveConditions& now);
  /// Outputs were powered back on; keys right after this are wake keys.
  void markOutputsWoke();

  template <typename Fn> void forEachSurface(Fn&& fn) {
    for (auto& instance : m_instances) {
      if (instance.surface != nullptr) {
        fn(*instance.surface);
      }
    }
  }

  /// Runs `fn` once every lock surface has acknowledged its fully revealed frame.
  /// Cleared if lock fails, unlocks, aborts, or the system resumes before dispatch.
  void runAfterSessionLocked(std::function<void()> fn);

  /// Revokes the grace window of the lock that runs or waits for an output: in-flight grace unlock stops
  /// working, and the window stays closed until that lock ends (sleep transitions call this).
  void resetGracePeriod();

  static void handleLocked(void* data, ext_session_lock_v1* lock);
  static void handleFinished(void* data, ext_session_lock_v1* lock);


private:
  struct Instance {
    std::uint32_t outputName = 0;
    wl_output* output = nullptr;
    std::string connectorName;
    std::unique_ptr<LockSurface> surface;
  };

  void syncInstances();
  // Runs a second later; makes the surfaces again when none is there for an output.
  void armSurfaceCheck();
  void checkSurfaces();
  // The outputs not captured within the timeout get no entry transition.
  [[nodiscard]] bool captureDesktopSnapshots(std::chrono::milliseconds timeout);
  void invalidateDesktopCaptures();
  [[nodiscard]] bool shouldCaptureDesktop() const;
  [[nodiscard]] bool unlockFades() const;
  [[nodiscard]] bool allSurfacesReady() const;
  bool tryFlushPendingAfterLocked();
  void dispatchPendingAfterLocked(bool timedOut = false);
  void cancelPendingAfterLocked();
  // Forgets the action parked for the lock process's "locked": its request ended without it, or the system resumed.
  void dropRemoteAfterLocked(std::string_view why);
  void armSleepReadyTimeout();
  void handleSleepReady();
  void suppressEntryTransition();
  void flushPendingOutputPowerOff();
  void armOutputPowerOffTimeout();
  void applyLockscreenStyle(LockSurface& surface) const;
  void applyOutputRestriction();
  void applyWallpaperStyleToSurfaces();
  void applyWallpaperPath(LockSurface& surface, const std::string& connectorName) const;
  void applyLivePace();
  [[nodiscard]] bool isInteractiveOutput(const WaylandOutput& output) const;
  void createInstance(const WaylandOutput& output);
  void chooseTransition();
  void handleTransitionStateChanged();
  void tryFinishAnimatedUnlock();
  void replayPendingKeys();
  // A key of the on-screen keyboard: it takes the path of a real key from the next loop turn on.
  void typeOnScreen(const KeyboardEvent& event);
  void dropPendingKeys();
  void finishUnlock();
  void notifyLockAborted();
  void abortLockStart();
  // Runs `event` through m_lifecycle; on the move to Idle sends the wire request, tears down and runs a queued relock.
  void endLock(LockLifecycle::Event event);
  void releaseLockObject(LockLifecycle::Wire wire);
  [[nodiscard]] bool unlocking() const noexcept { return m_lifecycle.phase() == LockLifecycle::Phase::Unlocking; }
  [[nodiscard]] bool starting() const noexcept { return m_lifecycle.phase() == LockLifecycle::Phase::Starting; }
  void clearInstances();
  void updatePromptOnSurfaces();
  void updateIndicatorsOnSurfaces();
  void applyIndicatorsToSurface(LockSurface& surface) const;
  void cycleKeyboardLayout();
  void handlePasswordEdited(const std::string& value);
  void tryAuthenticate();
  void handleAuthResult(LatestRequest::Ticket request, const PamAuthenticator::Result& result);
  // The stack asks for more than the password: the field takes that answer next.
  void showPamPrompt(
      LatestRequest::Ticket request, const PamAuthenticator::Prompt& prompt, std::shared_ptr<PamPromptChannel> channel
  );
  void answerPamPrompt();
  void acceptBiometric();
  void invalidatePendingAuthentication();
  void startFingerprint();
  void stopFingerprint();
  void handleBiometricStatus(const std::string& message, bool isError);
  void handleBiometricActivity(bool face, BiometricActivity activity);
  bool startLock(LockLifecycle::Relock reason, bool relock = false);
  // Someone is there: the saver goes, and its wait starts over. True when it was shown.
  bool wakeSaver(bool instant = false);
  void waitForSaver();
  void showSaver();
  [[nodiscard]] bool saverAllowed() const;
  // Something waits for the user that the saver must not hide.
  [[nodiscard]] bool wantsAttention() const;
  // What plays after waking from sleep, and on every other lock (Andromeda theme).
  [[nodiscard]] LockIntro wakeIntro() const;
  [[nodiscard]] LockIntro lockIntro() const;
  // Plays it on every lock surface now, or, while the screens are off, once they come back on.
  void playIntroWhenSeen(LockIntro intro);
  bool startLock(const LockLifecycle::Request& request);
  [[nodiscard]] bool passwordOnly() const noexcept { return m_lifecycle.reason() == LockLifecycle::Relock::Phone; }
  // Why face and fingerprint are off; None while they may unlock.
  [[nodiscard]] PasswordRequirement::Reason passwordReason() const noexcept;
  [[nodiscard]] bool biometricsAllowed() const noexcept {
    return passwordReason() == PasswordRequirement::Reason::None;
  }
  // This user is at the screen, and nobody is about to take it.
  [[nodiscard]] bool here() const noexcept { return !m_away && !m_leavingTimer.active(); }
  // Face and fingerprint of a held lock on or off, by the settings and by who is at the screen.
  void syncBiometrics();
  // Hides a password shown by its button on every display.
  void endPeeks();
  void dropAuthentication();
  void requirePassword(PasswordRequirement::Reason reason);
  // Stops face and fingerprint in a held lock once a password is required, else arms the timer for its age limit.
  void syncPasswordRequirement();
  [[nodiscard]] bool faceEnabled() const;
  [[nodiscard]] bool fingerprintEnabled() const;
  void startFace();
  [[nodiscard]] bool faceOnRequest() const;
  // A tap on the face glyph or Enter with an empty field (lockscreen.face_on_request).
  void requestFace();
  void stopFace();
  /// Passwordless grace window: any keypress or pointer movement beyond 5px unlocks
  /// without a password while the window is live (matches hyprlock).
  [[nodiscard]] bool isInGracePeriod() const noexcept;
  void tryGraceUnlock();
  /// Runs the lock-screen action bound to this chord. True when the chord is bound
  /// (even if suppressed as a wake key), so the key is consumed.
  bool tryActionShortcut(std::uint32_t sym, std::uint32_t modifiers);

  ShellWaylandConnection* m_wayland = nullptr;
  RenderContext* m_renderContext = nullptr;
  ConfigService* m_configService = nullptr;
  SharedTextureCache* m_textureCache = nullptr;
  SystemBus* m_systemBus = nullptr;
  CompositorPlatform* m_compositorPlatform = nullptr;
  LiveConditions m_liveConditions;
  ext_session_lock_v1* m_lock = nullptr;
  std::vector<Instance> m_instances;
  std::unordered_map<wl_output*, ScreencopyImage> m_desktopCaptures;
  PamAuthenticator m_authenticator;
  std::unique_ptr<FingerprintAuthenticator> m_fingerprint;
  std::unique_ptr<FaceAuthenticator> m_face;
  std::string m_user;
  security::SecureBuffer m_password;
  // Presses typed while the lock animates in, replayed once a surface takes input; wiped after use (password keys).
  static constexpr std::size_t kMaxPendingKeys = 128;
  std::vector<KeyboardEvent> m_pendingKeys;
  std::string m_status;
  wl_surface* m_pointerSurface = nullptr;
  // Who wrote m_status, and whether it is an error: a biometric hint must not replace a password failure.
  enum class StatusKind : std::uint8_t { Info, PasswordError, BiometricError };
  StatusKind m_statusKind = StatusKind::Info;
  // The last key gesture of this lock, empty for none.
  std::string m_keyNotice;
  // What face and fingerprint are doing now, for the unlock glyphs; a miss count goes up on every miss so the glyph
  // flashes once per miss.
  BiometricActivity m_faceActivity = BiometricActivity::Idle;
  BiometricActivity m_fingerprintActivity = BiometricActivity::Idle;
  std::uint32_t m_faceMisses = 0;
  std::uint32_t m_fingerprintMisses = 0;
  bool m_authenticating = false;
  // A password check that waits for the user's answer to a prompt of the PAM stack.
  struct PamPrompt {
    std::string text;
    std::shared_ptr<PamPromptChannel> channel;
  };
  std::optional<PamPrompt> m_pamPrompt;
  LatestRequest m_authRequest;
  LockLifecycle m_lifecycle;
  bool m_desktopCapturesPrimed = false;
  RequestEpoch m_desktopCaptureEpoch;
  // The lock that runs: superseded by the next one, cancelled when it ends.
  LatestRequest m_lockRequest;
  bool m_transitionSuppressed = false;
  bool m_unlockFinishQueued = false;
  std::optional<LockscreenTransition> m_activeTransition;
  LockscreenTransitionParams m_transitionParams;
  std::function<void()> m_pendingAfterLocked;
  RequestEpoch m_afterLockedEpoch;
  std::function<void(bool)> m_pendingOutputPowerOff;
  RequestEpoch m_outputPowerOffEpoch;
  bool m_outputPowerOffQueued = false;
  std::function<void()> m_onSessionLocked;
  std::function<void()> m_onSessionUnlocked;
  std::function<void()> m_onLockAborted;
  std::function<void()> m_onNoSurface;
  std::function<void()> m_onReadyForSleep;
  std::shared_ptr<void> m_aliveGuard = std::make_shared<int>(0);
  SessionActionRunner* m_sessionActions = nullptr;
  MprisService* m_mpris = nullptr;
  const WeatherService* m_weather = nullptr;
  HttpClient* m_httpClient = nullptr;
  LinkPhoneState* m_link = nullptr;
  LockClient* m_remote = nullptr;
  std::function<void()> m_remoteAfterLocked;
  // Decline pressed on the call card: declined after the next successful unlock if that call still rings.
  std::string m_pendingDecline;
  LockNoticeProvider m_notices;
  LockTimers m_timers;
  FileWatcher* m_files = nullptr;
  LockOpenPlayer m_openPlayer;
  PeopleService* m_people = nullptr;
  Timer m_suspendTimeoutTimer;
  Timer m_outputPowerOffTimer;
  Timer m_surfaceCheckTimer;
  int m_failedSurfaceChecks = 0;
  // CLOCK_BOOTTIME millis of the last resume or output power-on; guards wake keys.
  std::int64_t m_wokeAtMillis = 0;
  // Asked for while the screens were off (resume, a lock that turns them off); it plays when they wake.
  LockIntro m_introWhenScreenOn;
  double m_pointerEnterX = 0.0;
  double m_pointerEnterY = 0.0;
  Timer m_unlockTransitionTimer;
  // The screensaver comes when nobody used the lock screen for a while.
  Timer m_saverTimer;
  std::chrono::steady_clock::time_point m_lastInput;
  bool m_wakePress = false; // a press that only ended the saver: its release does nothing either
  std::vector<std::int64_t> m_rejectedAt;
  bool m_lastRejected = false;
  // The fingerprint listened when the last password was sent; PAM's notice on its refusal.
  bool m_fingerprintListened = false;
  std::string m_accountNotice;
  PasswordRequirement m_passwordRequirement;
  Timer m_passwordAgeTimer;
  bool m_away = false;
  bool m_plain = false;
  Timer m_leavingTimer; // from lockForSwitch() until AtScreen says who came, or the switch has failed
  // A reader answered in this process: only then does the lock screen explain why face and fingerprint are off.
  bool m_biometricsSeen = false;
  // Wrong passwords in this lock. The limit is pam_faillock's default `deny`, so a password lockout ends face and
  // fingerprint too.
  static constexpr int kMaxRejectedPasswords = 3;
  int m_rejectedPasswords = 0;
  PasswordPause m_passwordPause;
  AuthColumn::Status m_statusIsland;
  std::uint32_t m_clockGradientFrom = 0;
  std::uint32_t m_clockGradientTo = 0;
};
