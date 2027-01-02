#pragma once

#include "config/enum_option.h"
#include "design_tokens.h"
#include "tokens/lock.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

struct Config;

enum class LockscreenTransition : std::uint8_t {
  Fade = 0,
  Wipe = 1,
  Disc = 2,
  Stripes = 3,
  Zoom = 4,
  Honeycomb = 5,
  Vortex = 6,
  Pixel = 7,
  Diamond = 8,
  Golden = 9,
  Melt = 10,
};

// [lockscreen.screensaver]: the lock screen left alone fades to a picture and the clock
// (shell/lockscreen/lock_saver.h). How a moving picture plays is [wallpaper.live]'s.
struct LockSaverConfig {
  enum class Play : std::uint8_t { Always = 0, PluggedIn = 1, Never = 2 };
  Play play = Play::PluggedIn;
  // How long it plays before the screen goes off.
  int minutes = 5;
  std::string picture; // empty = the lock screen's wallpaper
  bool clock = true;

  bool operator==(const LockSaverConfig&) const = default;
};

// [lockscreen]
struct LockscreenConfig {
  bool enabled = true;
  // Lock on PrepareForSleep (lid close / systemctl suspend) via logind sleep-delay inhibit.
  // Distinct from idle/session lock_and_suspend actions.
  bool lockBeforeSuspend = true;
  // Lock a few seconds after every screen went off (idle, a key, IPC): waking the screen needs the password.
  bool lockAfterScreenOff = true;
  // Do Not Disturb while locked; a Do Not Disturb the user started before locking stays on after unlock.
  bool dnd = false;
  // Opt-in convenience window: allow passwordless unlock for this many seconds
  // after locking on any keypress or mouse movement beyond 5px. Defaults to 0
  // (disabled) so existing configurations keep requiring authentication; grace is
  // additionally revoked on sleep transitions (PrepareForSleep, Lock & Suspend)
  // and on logind resume as a defense in depth.
  int gracePeriodSeconds = 0;
  bool fingerprint = true;
  bool face = true;
  // Face unlock starts only on a tap on the face glyph or Enter with an empty field, never on its own.
  bool faceOnRequest = true;
  // "andromeda" (rulebook 9.15) or "ryoku" (the greeter's look, so login and unlock match).
  std::string theme = "andromeda";
  // picture | centered | glance | split | minimal | custom (centered with the placed widgets, as saved before `placed`)
  std::string layout = "picture";
  // The widgets the user placed freely show, in any layout.
  bool placed = false;
  // hidden: app + count only, and "Incoming call" without the caller; shown: full content.
  std::string notificationContent = "hidden";
  // Shown under the account, for example a phone number to call if found.
  std::string ownerMessage;
  // The Andromeda logo above the clock (shell/auth/logo_mark.h). It comes to life after waking from sleep, and is still
  // on every other lock.
  bool logo = false;
  // The same logo on the login screen, where it plays once.
  bool logoOnLogin = false;
  // The logo's eye alone (shell/auth/lock_eye.h): it peeks over the edges of the lock screen and answers what the user
  // does. Not while the whole logo shows.
  bool eye = true;
  // Greeting line under the clock (shell/auth/greeting_style.h): the user's text, at most 24 characters, played once
  // with an animation at the moments switched on below.
  bool greeting = false;
  std::string greetingText = "Hello";
  // flowing | handwritten | elegant | brush | serif | rounded | clock
  std::string greetingFont = "flowing";
  // write | rise | blur | type | shimmer
  std::string greetingAnimation = "write";
  // stay: the line stays after it plays; fade: it shows only while it plays.
  std::string greetingAfter = "stay";
  // Plays on the login screen, after waking from sleep, and on every other lock.
  bool greetingOnStartup = true;
  bool greetingOnWake = true;
  bool greetingOnLock = false;
  // Clock style id (shell/auth/clock_style.h); s | m | l | xl | fill, empty = the layout's size.
  std::string clockStyle = "flex";
  std::string clockSize;
  // "x,y" in thousandths of the screen (clockPlaceFor), for the layout "picture"; empty: where it suits the picture.
  std::string clockPlace;
  bool clockSeconds = false;
  // The hours over the minutes, in a style of one line (clockStacks).
  bool clockStacked = false;
  // Behind what stands in front in the picture.
  bool clockDepth = true;
  // Font axes of the clock (clock_style.h ClockAxisValues): 0 (round -1) = the style's own value; slant in degrees.
  int clockWeight = 0;
  int clockWidth = 0;
  int clockRound = -1;
  int clockSlant = 0;
  // solid | glass | tint
  std::string clockMaterial = "glass";
  // The glass of the clock from 0, clear, to 100, frosted.
  int clockFrost = 0;
  // white | accent | wallpaper | gradient | #rrggbb
  std::string clockColor = "white";
  // Looks the user kept in the editor, for both of its sides (editor::textOf), the oldest first.
  std::vector<std::string> looks;
  // This screen and the desktop as they were before a look was put on them; empty: none was.
  std::string lookBefore;
  std::string desktopLookBefore;
  // Motion styles animate (morph, breathing width, caret blink); off under Reduce Motion and power saver as well.
  bool clockMotion = true;
  // Small widgets in the widget row (weather | battery | phone | notifications), <= 4; empty = the layout's own row.
  std::vector<std::string> widgets;
  // Centered card under the widget row: media | phone | notifications | none.
  std::string bottomSlot = "media";
  bool allowEmptyPassword = false;
  std::vector<LockscreenTransition> transitions = {LockscreenTransition::Fade,    LockscreenTransition::Wipe,
                                                   LockscreenTransition::Disc,    LockscreenTransition::Stripes,
                                                   LockscreenTransition::Zoom,    LockscreenTransition::Honeycomb,
                                                   LockscreenTransition::Vortex,  LockscreenTransition::Pixel,
                                                   LockscreenTransition::Diamond, LockscreenTransition::Golden,
                                                   LockscreenTransition::Melt};
  float blurIntensity = 0.5F;
  float tintIntensity = Tokens::componentLockDim;
  std::string wallpaper;
  // The folder that the pickers list for the lock screen. Empty: the desktop's wallpaper folder.
  std::string wallpaperDirectory;
  // Per display: connector name -> image path; wins over `wallpaper` on that display.
  std::unordered_map<std::string, std::string> wallpaperOutputs;
  LockSaverConfig screensaver;

  bool operator==(const LockscreenConfig&) const = default;
};

constexpr EnumOption<LockSaverConfig::Play> kLockSaverPlays[] = {
    {LockSaverConfig::Play::Always, "always", "settings.options.lockscreen.screensaver.always"},
    {LockSaverConfig::Play::PluggedIn, "plugged-in", "settings.options.lockscreen.screensaver.plugged-in"},
    {LockSaverConfig::Play::Never, "never", "settings.options.lockscreen.screensaver.never"},
};

constexpr EnumOption<LockscreenTransition> kLockscreenTransitions[] = {
    {LockscreenTransition::Diamond, "diamond", "settings.options.lockscreen.transition.diamond"},
    {LockscreenTransition::Disc, "disc", "settings.options.lockscreen.transition.disc"},
    {LockscreenTransition::Fade, "fade", "settings.options.lockscreen.transition.fade"},
    {LockscreenTransition::Golden, "golden", "settings.options.lockscreen.transition.golden"},
    {LockscreenTransition::Honeycomb, "honeycomb", "settings.options.lockscreen.transition.honeycomb"},
    {LockscreenTransition::Melt, "melt", "settings.options.lockscreen.transition.melt"},
    {LockscreenTransition::Pixel, "pixel", "settings.options.lockscreen.transition.pixel"},
    {LockscreenTransition::Stripes, "stripes", "settings.options.lockscreen.transition.stripes"},
    {LockscreenTransition::Vortex, "vortex", "settings.options.lockscreen.transition.vortex"},
    {LockscreenTransition::Wipe, "wipe", "settings.options.lockscreen.transition.wipe"},
    {LockscreenTransition::Zoom, "zoom", "settings.options.lockscreen.transition.zoom"},
};

// The lock screen settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const LockscreenConfig& lockscreenSettings(const Config& config);

// Whether the lock draws the widgets the user placed freely.
[[nodiscard]] bool showsPlacedWidgets(const LockscreenConfig& lock);
// Whether the screensaver comes now, by the power source and the power saver.
[[nodiscard]] constexpr bool lockSaverPlays(const LockSaverConfig& config, bool onBattery, bool powerSaver) noexcept {
  return !powerSaver
      && (config.play == LockSaverConfig::Play::Always
          || (config.play == LockSaverConfig::Play::PluggedIn && !onBattery));
}
[[nodiscard]] bool isLockScreenEnabled(const Config& config);
[[nodiscard]] bool shouldLockBeforeSuspend(const Config& config);
// The unlock fades into the desktop unless someone chose effects of their own: those play backwards on unlock. None
// chosen: no animation at all.
[[nodiscard]] bool unlockFades(const LockscreenConfig& config);
[[nodiscard]] bool shouldLockAfterScreenOff(const Config& config);
