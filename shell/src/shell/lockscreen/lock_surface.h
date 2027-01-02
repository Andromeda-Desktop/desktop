#pragma once

#include "shell/lockscreen/lock_glass.h"
#include "shell/lockscreen/lock_prompt_hint.h"

#include "compositors/screencopy_capture.h"
#include "config/config_service.h"
#include "core/timer_manager.h"
#include "lock_notice/lock_timers.h"
#include "lockscreen/lockscreen_settings.h"
#include "render/animation/animation_manager.h"
#include "render/core/color.h"
#include "render/core/shared_texture_cache.h"
#include "render/core/texture_manager.h"
#include "render/scene/input_dispatcher.h"
#include "render/scene/node.h"
#include "security/secure_buffer.h"
#include "shell/auth/auth_chrome.h"
#include "shell/auth/auth_clock.h"
#include "shell/auth/auth_column.h"
#include "shell/auth/password_peek.h"
#include "shell/auth/clock_placer.h"
#include "shell/auth/clock_style.h"
#include "shell/auth/ryoku_auth_scene.h"
#include "shell/lockscreen/lock_alert.h"
#include "shell/lockscreen/lock_call_card.h"
#include "shell/lockscreen/lock_cards.h"
#include "shell/lockscreen/lock_intro.h"
#include "shell/lockscreen/lock_phone_row.h"
#include "shell/lockscreen/lock_saver.h"
#include "shell/lockscreen/lock_timer_card.h"
#include "widgets/lockscreen_login_box.h"
#include "shell/lockscreen/lockscreen_transition.h"
#include "shell/lockscreen/password_requirement.h"
#include "shell/osk/osk_overlay.h"
#include "wallpaper/live_picture.h"
#include "wallpaper/wallpaper_depth.h"
#include "wayland/surface.h"
#include "tokens/lock.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

struct ext_session_lock_surface_v1;
struct ext_session_lock_v1;
struct wl_output;

class Button;
class Box;
class Flex;
class Glyph;
class HttpClient;
class Image;
class Input;
class Label;
class LinkPhoneState;
class MprisService;
class PeopleService;
class Renderer;
class SessionActionRunner;
class WallpaperNode;
class WeatherService;
struct KeyboardEvent;
struct PointerEvent;
struct SessionAction;

class LockscreenWidgetsHost;

inline constexpr float kLockTransitionDurationMs = 800.0F;
// The way back is short: the user is already let in, and the desktop takes no input until it ends.
inline constexpr float kUnlockTransitionDurationMs = 200.0F;
inline constexpr float kLockTransitionEdgeSmoothness = 0.3F;

// How a still wallpaper shows blurred on a screen of width x height logical px at the Blur setting `intensity`.
[[nodiscard]] SharedTextureScreen lockBlurredScreen(
    int width, int height, WallpaperFillMode fillMode, Color fillColor, const WallpaperSpanParams& span,
    float intensity
);
// The power-saver profile is active: clock motion stops (set by Application::syncLockStreamPause).
void setLockClockPowerSaver(bool powerSaver);
// lockscreen.clock_* as the shared clock options (lock screen and its editor).
[[nodiscard]] AuthClockOptions lockClockOptions(const LockscreenConfig& lock, bool h24);
// The Andromeda logo from the config; `play` and `waiting` as in lockGreetingOptions.
[[nodiscard]] AuthLogoOptions lockLogoOptions(const LockscreenConfig& lock, std::uint32_t play, bool waiting = false);
// The logo's eye on its own (lockscreen.eye): not beside the whole logo, which has it on the A.
[[nodiscard]] bool lockEyeShown(const LockscreenConfig& lock) noexcept;
// The eye fields of the auth column; `arrivals` counts the times the lock screen came up or the computer woke on it.
void fillLockEye(AuthColumn::State& state, const LockscreenConfig& lock, std::uint32_t arrivals);
// The lock screen greeting from the config; `play` is the surface's play count (LockSurface::playIntro).
// `waiting`: a play is on its way, so the greeting stays hidden until it starts.
[[nodiscard]] AuthGreetingOptions
lockGreetingOptions(const LockscreenConfig& lock, std::uint32_t play, bool waiting = false);
// The lockscreen.widgets / bottom_slot choice and the widget values (battery, weather) for LockCards.
void fillLockWidgetData(
    LockCards::Data& data, const LockscreenConfig& lock, const WeatherService* weather, const AuthColumn::Status& status
);

class LockSurface : public WaylandSurface {
public:
  explicit LockSurface(WaylandConnection& connection, ConfigService* config = nullptr);
  ~LockSurface() override;

  using Surface::initialize;
  bool initialize() override { return false; }
  bool initialize(ext_session_lock_v1* lock, wl_output* output, std::int32_t scale);
  void setLockedState(bool locked);
  void setPromptState(std::string user, std::string_view password, std::string status, bool error, bool authenticating);
  void setKeyboardIndicators(bool capsLock, bool hasMultipleLayouts, bool layoutSwitchable, std::string layoutLabel);
  // Told where the password hint is; empty for none.
  void setKeyNotice(std::string notice);
  // Escape: the layouts that always show the column drop the blur at once; Glance keeps its sheet until it is idle.
  void endUnlocking();
  // A depth mask that is not there yet is waited for on `files`.
  void setFileWatcher(FileWatcher* files) { m_clockGlass.setFileWatcher(files); }
  // Auth facts the Andromeda column shows beyond the status line.
  struct AuthExtras {
    PasswordRequirement::Reason passwordReason = PasswordRequirement::Reason::None;
    // What the PAM stack asks for now in place of the password ("Verification code"); empty = the password.
    std::string prompt;
    // The last error was a wrong password (shake), not a PAM error.
    bool rejected = false;
    bool face = false;
    // Face unlock waits for a tap on its glyph or Enter with an empty field.
    bool faceOnRequest = false;
    bool fingerprint = false;
    // Off until the next lock: too many face misses, the camera unusable, too many fingerprint misses.
    bool faceExhausted = false;
    bool faceUnavailable = false;
    bool fingerprintLockedOut = false;
    bool fingerprintBusy = false;
    bool fingerprintPaused = false;
    // The system's notice on the last refused password (PAM), until the next attempt.
    std::string accountNotice;
    // What each check is doing now (the unlock glyphs' look); the counts go up once per miss.
    BiometricActivity faceActivity = BiometricActivity::Idle;
    BiometricActivity fingerprintActivity = BiometricActivity::Idle;
    std::uint32_t faceMisses = 0;
    std::uint32_t fingerprintMisses = 0;
    bool operator==(const AuthExtras&) const = default;
  };
  void setAuthExtras(const AuthExtras& extras);
  void setStatus(const AuthColumn::Status& status);
  // Gradient clock colors, packed 0xRRGGBBAA.
  void setClockGradient(std::uint32_t from, std::uint32_t to);
  void setTextureCache(SharedTextureCache* cache) noexcept { m_textureCache = cache; }
  // LockScreen::setPlain. Set it before setPeople().
  void setPlain(bool plain) noexcept { m_plain = plain; }
  void setWallpaperPath(std::string wallpaperPath);
  void setWallpaperFillMode(WallpaperFillMode fillMode);
  // This output's part of a spanned wallpaper; all zero in every other fill mode.
  void setWallpaperSpan(const WallpaperSpanParams& span);
  void setWallpaperCoverage(TextureCoverage coverage);
  void setWallpaperFillColor(Color fillColor);
  // The desktop snapshot taken before lock, used only by the entry transition.
  void setDesktopCapture(std::optional<ScreencopyImage> capture);
  void configureTransition(std::optional<LockscreenTransitionKind> transition, const LockscreenTransitionParams& params);
  void startEnterTransition();
  void suppressEntryTransition();
  // `fades`: fade into the desktop where the compositor can, in place of the transition played backwards.
  void startExitTransition(bool fades);
  [[nodiscard]] bool transitionInputReady() const noexcept;
  [[nodiscard]] bool exitTransitionComplete() const noexcept;
  void setTransitionCallback(std::function<void()> callback) { m_transitionCallback = std::move(callback); }
  void setBackgroundStyle(float blurIntensity, float tintIntensity);
  // A video or shader plays over the wallpaper: nothing of the still picture stands in front of the clock.
  void setLiveWallpaper(bool live);
  // An animated SVG plays over its still at this pace.
  void setLivePace(const LivePace& pace);
  void tickLivePicture();
  // The screensaver (lock_saver.h), with a picture of its own or, empty, over the lock's wallpaper.
  void showSaver(const std::string& picture, bool clock);
  void hideSaver(bool instant = false);
  [[nodiscard]] bool saverShown() const noexcept { return m_saver->wanted(); }
  // Nothing on it is open or in use.
  [[nodiscard]] bool restsForSaver() const;
  // The frame ticks of a surface whose widgets need none.
  void useLiveTicks();
  // A depth mask may have been made for the wallpaper shown.
  void depthMasksChanged();
  void setBlackout(bool blackout);
  [[nodiscard]] bool isBlackout() const noexcept { return m_blackout; }
  void setOnLogin(std::function<void()> onLogin);
  // A tap on the face glyph: face unlock starts only on this or on Enter with an empty field.
  void setOnFaceRequest(std::function<void()> onFaceRequest) { m_onFaceRequest = std::move(onFaceRequest); }
  void setOnDeclineCall(std::function<void(const std::string&)> onDeclineCall);
  void setOnAppCall(std::function<void(std::uint32_t id, bool accept)> onAppCall);
  void setOnCycleLayout(std::function<void()> onCycleLayout);
  void setOnPasswordChanged(std::function<void(const std::string&)> onPasswordChanged);
  void setLoginBoxServices(
      SessionActionRunner* sessionActions, MprisService* mpris, const WeatherService* weather, HttpClient* httpClient
  );
  void setPhoneServices(const LinkPhoneState* link);
  // Switch user in the bottom left corner; again when the service's list changes.
  void setPeople(PeopleService* people);
  // Restart and Shut Down wait for an unlock while somebody else is logged in: true shows why nothing happens.
  bool refuseForOthers(std::string_view action);
  void setNoticeProvider(LockNoticeProvider notices);
  void setTimers(LockTimers timers);
  void setOpenPlayer(LockOpenPlayer openPlayer) { m_openPlayer = std::move(openPlayer); }
  void selectAllPassword();
  void clearPasswordSelection();
  void onThemeChanged();
  void onGpuResourcesInvalidated();
  void prepareForGraphicsReset() noexcept;
  void forceRepaintAfterResume();
  // Plays the greeting (lockscreen.greeting) and the logo (lockscreen.logo) once from the start; finishIntro takes
  // playing ones to their end.
  void playIntro(LockIntro intro);
  void finishIntro();
  // Hides them until the next playIntro: the lock waits for the screens to come on before they play.
  void holdIntro(LockIntro intro);
  void onPointerEvent(const PointerEvent& event);
  // True on Down: the finger landed on the on-screen keyboard, which keeps it. Each finger types on its own.
  bool onTouchEvent(const TouchEvent& event);
  // What the on-screen keyboard types, as a real keyboard's events. It runs inside the surface's own input handling, so
  // the receiver takes the key up on the next loop turn.
  void setOnScreenKey(std::function<void(const KeyboardEvent&)> key) { m_onScreenKey = std::move(key); }
  void onKeyboardEvent(const KeyboardEvent& event);
  // True when the key was for a button or an open menu: Tab, and the keys that work on the focused one. It comes before
  // every other meaning of the key, so Enter on a button never sends the password.
  bool onChromeKey(const KeyboardEvent& event);
  // A key came up: it may have held the button that shows the password.
  void onKeyReleased(std::uint32_t key) { m_peek.keyReleased(key); }
  // Hides the password, and does not wait for a frame the display may never ask for: a copy of what the lock screen
  // showed last (sleep, the fade to the desktop) has no letter of it.
  void endPeek() { m_peek.end(); }
  [[nodiscard]] wl_output* output() const noexcept { return m_output; }
  void syncOutputScale(std::int32_t bufferScale, std::uint32_t configuredScaleNumerator);
  [[nodiscard]] Node* widgetLayer() noexcept { return m_widgetLayer; }
  // Above the wallpaper, below the tint: a video or shader wallpaper from the lock helper.
  [[nodiscard]] Node* liveWallpaperLayer() noexcept { return m_liveWallpaperLayer; }
  void setOutputKey(std::string outputKey) { m_outputKey = std::move(outputKey); }
  // How bright the picture is, as it is shown.
  [[nodiscard]] LumaGrid wallpaperLuma(float sw, float sh) const;
  // The clock's glass and that of the texts on it.
  [[nodiscard]] LockGlass& glass() noexcept { return m_clockGlass; }
  void setWidgetsHost(LockscreenWidgetsHost* host) noexcept { m_widgetsHost = host; }

  [[nodiscard]] bool readyForSleep() const noexcept { return m_sleepFrameReady; }
  void setSleepReadyCallback(std::function<void()> callback) { m_sleepReadyCallback = std::move(callback); }

  static void handleConfigure(
      void* data, ext_session_lock_surface_v1* lockSurface, std::uint32_t serial, std::uint32_t width,
      std::uint32_t height
  );

protected:
  void render() override;
  void onFrameCallbackDone() override;
  [[nodiscard]] bool wantsFrameDone() const override;

private:
  struct AndromedaScene {
    AuthColumn column;
    bool shownError = false;
  };
  struct RyokuScene {
    // The dial sweeps smoothly, then steps once a second.
    struct Sweep {
      AnimationManager::Id animation;
    };
    struct Stepping {
      Timer clock;
    };
    RyokuAuthScene scene;
    std::variant<Sweep, Stepping> dial;
    bool shownError = false;
  };

  struct ForecastColumn {
    Flex* column = nullptr;
    Label* day = nullptr;
    Glyph* glyph = nullptr;
    Label* temps = nullptr;
  };

  enum class TransitionPhase : std::uint8_t {
    Disabled,
    Cover,
    FinalPrime,
    Ready,
    Entering,
    EnterEndpoint,
    Stable,
    Exiting,
    ExitComplete,
  };

  void prepareFrame(bool needsUpdate, bool needsLayout);
  // The wallpaper as the glass clock's depth takes it: empty unless a still picture is drawn sharp.
  [[nodiscard]] ClockBackdrop clockBackdrop(float screenWidth, float screenHeight) const;
  [[nodiscard]] bool ensureTransitionCaptureTexture();
  void layoutCoverOnly(std::uint32_t width, std::uint32_t height);
  void layoutTransitionCover();
  void syncTransitionCover();
  void syncClockShown();
  void cancelTransitionAnimation();
  void beginEnterAnimation();
  void notifyTransitionStateChanged();
  [[nodiscard]] bool enterTransitionShowing() const noexcept;
  void invalidateSleepFrame();
  static void handleSleepFrameDone(void* data, wl_callback* callback, std::uint32_t callbackData);
  void applyWallpaperTexture();
  void syncBlurredCopy();
  // Which pictures show under the dim, and whether the compositor blurs behind the surface.
  void applyBackdrop();
  // The brightness of the sharp wallpaper as it lies on the output; empty = unknown.
  // Black at tint_intensity (rulebook 9.15), raised until the text of `place` reaches 4.5:1, at rest and unlocked.
  void updateBackdropDim(const AuthPlacement& place, AuthDimSlots slots, float sw, float sh);
  void applyBackdropDim();
  // The black as drawn and the value it glides to.
  struct BackdropDim {
    float drawn = 0.0F;
    float wanted = 0.0F;
    AnimationManager::Id glide = 0;
  };
  void setBackdropDim(BackdropDim& dim, float wanted);
  // With blur on and a compositor that blurs (ext-background-effect-v1), the surface asks the compositor to blur the
  // cached wallpaper behind it, and draws none of its own where the blurred picture is to show.
  void syncBlurRegion(bool enabled, std::uint32_t width, std::uint32_t height);
  void releaseCaptureTextures();
  void layoutScene(std::uint32_t width, std::uint32_t height);
  void updateCopy();
  void updateAccessibleField();
  void syncRegularExtras(Renderer& renderer);
  void rebuildSessionButtons();
  void ensureLayoutChipInPasswordRow();
  [[nodiscard]] std::vector<SessionAction> resolveSessionActions() const;
  void layoutRyoku(
      RyokuScene& ryoku, Renderer& renderer, float sw, float sh, const lockscreen_login_box::LoginBoxStyle& style
  );
  void layoutSaver(Renderer& renderer, float sw, float sh);
  void layoutAndromeda(AndromedaScene& andromeda, Renderer& renderer, float sw, float sh);
  // The layout as set; the auth column goes by it.
  [[nodiscard]] AuthLayout authLayout() const;
  // The column shows only while the user unlocks (Glance, Picture).
  [[nodiscard]] bool columnRests() const;
  // Any input on the surface: a column that rests comes; an unlock that runs stays.
  void noteInput();
  // The column and the blur go in (rulebook 9.15), and out again after 10 s idle with an empty field.
  void startUnlocking();
  void restartUnlockIdle();
  // Pointer press on the session button or its menu; true when the chrome took the press.
  bool handleChromePress(float x, float y);
  // Does what a press on that control of the chrome does; false = there is none, and no menu closed.
  bool pressChrome(AuthChrome::Hit hit);
  void closeChromeMenus();
  // The controls of the Picture layout's row.
  void fillChromeRow(AuthChrome::State& chrome, bool chromeShown) const;
  // The column goes, and what is open beside it in the row's layout.
  void rest();
  // The row comes and goes with the column; in the other layouts the chrome stays.
  void syncChromeShown();
  void attachKeyboard();
  void configureKeyboard();
  // Runs the held key's repeat, and waits for the next one.
  void scheduleKeyboardRepeat();
  [[nodiscard]] bool keyboardPress(OskModel::Contact contact, float x, float y);
  // Runs power menu item `index`, or first asks with the inhibitor alert when another app blocks it.
  void requestPower(int index);
  void invokeSessionAction(const SessionAction& cfg);
  void runPower(int index, bool skipInhibitors);
  void startAndromedaClock();
  void startRyokuSweep();
  void startRyokuStepping(RyokuScene& ryoku);
  [[nodiscard]] lockscreen_login_box::LoginBoxStyle resolveLoginStyle() const;
  [[nodiscard]] bool isLoginBoxEnabled() const;
  [[nodiscard]] lock_prompt::Input promptInput() const;
  [[nodiscard]] std::string resolveStatusText(const lockscreen_login_box::LoginBoxStyle& style, bool& isError) const;
  [[nodiscard]] bool passwordFieldContainsPoint(float sceneX, float sceneY) const;
  void focusPasswordField();

  ext_session_lock_surface_v1* m_lockSurface = nullptr;
  wl_output* m_output = nullptr;
  bool m_receivedConfigure = false;
  ConfigService* m_config = nullptr;
  // Declared before m_root so it outlives the scene: ~Node cancels its animations through this manager.
  AnimationManager m_animations;
  Node m_root;
  Node* m_backgroundLayer = nullptr;
  Node* m_clockHolder = nullptr; // Andromeda's clock and date, which stay in the screensaver
  Node* m_content = nullptr;     // all but the wallpaper, that clock and the transition's cover
  Node* m_widgetLayer = nullptr;
  Node* m_liveWallpaperLayer = nullptr;
  std::unique_ptr<LivePicture> m_live; // in m_liveWallpaperLayer
  std::unique_ptr<LockSaver> m_saver;
  LockscreenTransitionCover* m_transitionCover = nullptr;
  WallpaperNode* m_wallpaper = nullptr;
  Box* m_tintOverlay = nullptr;
  Box* m_backdrop = nullptr;
  Flex* m_loginPanel = nullptr;
  LockPhoneRow m_phoneRow;
  // Andromeda theme: media card, chips, Glance cards, Split widgets (rulebook 9.15).
  LockCards m_cards;
  LockCallCard m_callCard;
  LockTimerCard m_timerCard;
  // Session button + power menu (rulebook 9.15): Sleep, Restart, Shut down; switch user.
  AuthChrome m_chrome;
  PasswordPeek m_peek;
  // The last frame drawn has the password in plain letters.
  bool m_plainOnScreen = false;
  LockAlert m_alert;
  // Drawn inside the lock surface: nothing of another surface shows over a lock.
  OskOverlay m_keyboard;
  Timer m_keyboardRepeat;
  std::function<void(const KeyboardEvent&)> m_onScreenKey;
  // The power menu flow. Items and actions: 0 Sleep, 1 Restart, 2 Shut down.
  struct PowerIdle {};
  struct PowerMenu {
    int hover = -1; // the item under the pointer; -1 = none
  };
  struct PowerChecking { // waiting on logind's inhibitor list for `action`
    int action = 0;
  };
  struct PowerAlert { // the inhibitor alert asks before `action`
    int action = 0;
  };
  using PowerState = std::variant<PowerIdle, PowerMenu, PowerChecking, PowerAlert>;
  PowerState m_power;
  // The only writer of m_power. Any state returns to Idle; otherwise Idle -> Menu -> (Menu | Checking) -> Alert.
  // Returns false and changes nothing for any other move.
  bool setPower(PowerState next);
  PeopleService* m_people = nullptr;
  std::vector<AuthPerson> m_others;
  // The list of the others is open; the person under the pointer, -1 = none.
  bool m_peopleOpen = false;
  int m_peopleHover = -1;
  void closePeople();
  void switchTo(int person);
  // Shown as an error hint when logind refused to override the inhibitors; cleared on the next key.
  std::string m_powerError;
  std::function<void(const std::string&)> m_onDeclineCall;
  std::function<void(std::uint32_t, bool)> m_onAppCall;
  // Device whose ringing call the user chose to decline on this surface.
  std::string m_declinePending;
  std::pair<std::uint32_t, bool> m_appCallPending; // the app call, and whether it is to be answered
  const LinkPhoneState* m_link = nullptr;
  LockNoticeProvider m_notices;
  LockTimers m_timers;
  LockOpenPlayer m_openPlayer;
  Flex* m_infoRow = nullptr;
  Flex* m_mediaBlock = nullptr;
  Image* m_mediaArt = nullptr;
  Glyph* m_mediaFallbackGlyph = nullptr;
  Flex* m_mediaTextColumn = nullptr;
  Label* m_mediaTitle = nullptr;
  Label* m_mediaArtist = nullptr;
  Flex* m_weatherBlock = nullptr;
  Flex* m_weatherCurrent = nullptr;
  Glyph* m_weatherGlyph = nullptr;
  Flex* m_weatherTextColumn = nullptr;
  Label* m_weatherTemp = nullptr;
  Label* m_weatherMeta = nullptr;
  Flex* m_forecastRow = nullptr;
  std::array<ForecastColumn, 5> m_forecastColumns{};
  Flex* m_authPanel = nullptr;
  Label* m_authLabel = nullptr;
  Flex* m_loginContentRow = nullptr;
  Input* m_passwordField = nullptr;
  Button* m_passwordRevealButton = nullptr;
  Button* m_loginButton = nullptr;
  // lockscreen.theme at construction picks the scene; it stays for the surface's life.
  std::variant<AndromedaScene, RyokuScene> m_scene;
  LockGlass m_clockGlass;
  // Picture layout: where the time goes in the wallpaper.
  ClockPlacer m_clockPlacer{WallpaperDepth::defaultCacheDir()};
  // The clock has no place yet, or what stands in front of it there is not cut yet.
  bool m_clockUnplaced = false;
  bool m_liveWallpaper = false;
  // The wallpaper is sharp until the user unlocks, then blurred along the column's motion (rulebook 9.15).
  bool m_restsSharp = false;
  // Minimal layout: the island shows after the first pointer move of this lock.
  bool m_pointerMoved = false;
  // Times the greeting and the logo were asked to play; the auth column plays on each new value.
  std::uint32_t m_greetingPlay = 0;
  std::uint32_t m_logoPlay = 0;
  std::uint32_t m_eyeArrivals = 0;
  void startIntro(LockIntro intro);
  // A play asked for while the enter transition still covers the column waits for it to end.
  LockIntro m_introAfterEnter;
  // holdIntro: a play waits for the screens to come on.
  LockIntro m_introHeld;
  AuthExtras m_authExtras;
  AuthColumn::Status m_statusIsland;
  std::uint32_t m_clockGradientFrom = 0;
  std::uint32_t m_clockGradientTo = 0;
  Timer m_andromedaClock;
  // Runs only while the user unlocks.
  Timer m_unlockIdle;
  // The next second of the timer card.
  Timer m_timerSecond;
  // Clock style font file -> the family fontconfig registered it under.
  std::uint32_t m_configuredWidth = 0;
  std::uint32_t m_configuredHeight = 0;
  Button* m_layoutChip = nullptr;
  Flex* m_sessionRow = nullptr;
  std::vector<Button*> m_sessionButtons;
  SharedTextureCache* m_textureCache = nullptr;
  SharedTextureCache::Lease m_wallpaperLease;
  SharedTextureCache::Lease m_pendingWallpaperLease;
  // A picture that rests sharp: its blurred copy, held before the column asks for it, of the picture m_blurredPath.
  SharedTextureCache::Lease m_blurredLease;
  SharedTextureCache::Lease m_pendingBlurredLease;
  SharedTextureRequest m_blurredRequest;
  std::string m_blurredPath;
  TextureHandle m_transitionCaptureTexture{};
  std::optional<ScreencopyImage> m_desktopCapture;
  LockscreenTransitionKind m_transition = LockscreenTransitionKind::Fade;
  LockscreenTransitionParams m_transitionParams;
  TransitionPhase m_transitionPhase = TransitionPhase::Disabled;
  AnimationManager::Id m_transitionAnimation = 0;
  float m_transitionProgress = 1.0F;
  float m_blurIntensity = 0.5F;
  float m_tintIntensity = Tokens::componentLockDim;
  // The black over the wallpaper at rest and unlocked; the overlay moves between them with the column.
  BackdropDim m_restDim;
  BackdropDim m_unlockDim;
  // The column has something to say that the user must see at rest (a refused password, a locked reader).
  bool m_columnTells = false;
  // The locked screen has shown a dim made for its picture: later changes glide.
  bool m_dimShown = false;
  float m_regularContentScale = 1.0F;
  bool m_blackout = false;
  bool m_enterTransitionRequested = false;
  std::uint64_t m_blurRegionKey = 0; // width << 32 | height of the region sent; 0 when none
  std::string m_wallpaperPath;
  std::string m_shownWallpaperPath;
  std::string m_pendingWallpaperPath;
  WallpaperFillMode m_wallpaperFillMode = WallpaperFillMode::Crop;
  WallpaperSpanParams m_wallpaperSpan{};
  TextureCoverage m_wallpaperCoverage;
  Color m_wallpaperFillColor = rgba(0.0F, 0.0F, 0.0F, 0.0F);
  bool m_wallpaperDirty = false;
  InputDispatcher m_inputDispatcher;
  std::function<void()> m_onLogin;
  std::function<void()> m_onFaceRequest;
  std::function<void()> m_onCycleLayout;
  std::function<void(const std::string&)> m_onPasswordChanged;
  bool m_locked = false;
  bool m_plain = false;
  std::string m_user;
  security::SecureBuffer m_password;
  std::string m_status;
  bool m_error = false;
  bool m_authenticating = false;
  bool m_capsLock = false;
  std::string m_keyNotice;
  bool m_hasMultipleLayouts = false;
  bool m_layoutSwitchable = false;
  std::string m_layoutLabel;
  std::string m_outputKey;
  LockscreenWidgetsHost* m_widgetsHost = nullptr;
  wl_callback* m_sleepFrameCallback = nullptr;
  bool m_sleepFrameReady = false;
  std::function<void()> m_sleepReadyCallback;
  std::function<void()> m_transitionCallback;

  SessionActionRunner* m_sessionActions = nullptr;
  MprisService* m_mpris = nullptr;
  const WeatherService* m_weather = nullptr;
  HttpClient* m_httpClient = nullptr;
  std::unordered_set<std::string> m_pendingArtDownloads;
  std::shared_ptr<void> m_aliveGuard = std::make_shared<int>(0);
  std::string m_lastArtUrl;
  std::string m_lastMediaTitle;
  std::string m_lastMediaArtist;
  std::string m_lastWeatherFingerprint;
  std::vector<std::string> m_lastSessionActionKeys;
};
