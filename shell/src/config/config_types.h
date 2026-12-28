#pragma once

#include "config/color_spec.h"
#include "config/config_limits.h"
#include "config/enum_option.h"
#include "config/feature_values.h"
#include "config/override_value.h"
#include "config/widget_setting_value.h"
#include "core/input/key_chord.h"
#include "core/input/keybind_matcher.h"
#include "render/core/wallpaper_types.h"
#include "util/chrome_hiding.h"
#include "ui/shadow_style.h"
#include "ui/style.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

struct WaylandOutput;

struct ShellGreeterSyncConfig {
  // Optional shell prefix before the apply helper and staging directory. Legacy
  // sync accepts the configured escalator directly. Secure sync also appends
  // --sync, so that prefix must ultimately invoke pkexec to provide PKEXEC_UID.
  // Empty selects the protocol's default escalator.
  std::string privilegeCommand;
  bool autoSync = true;

  bool operator==(const ShellGreeterSyncConfig&) const = default;
};

[[nodiscard]] std::vector<KeyChord> defaultKeybindSet(KeybindAction action);

// Keeps the user's own override values at `paths` and outside values at `outside` across grouped commits (a Desktop
// Layout row): Save copies them to the state file once the commit lands, Restore puts `paths` back inside the commit
// (leaving `outside` for the caller via stashedOutside) and drops the stash.
struct OverrideStash {
  enum class Op : std::uint8_t { Save, Restore };
  Op op = Op::Save;
  std::string owner;
  std::vector<std::vector<std::string>> paths;
  std::vector<std::pair<std::vector<std::string>, std::string>> outside;
};

// The types that round their own pills and groups with `widget.<name>.capsule_radius`.
[[nodiscard]] bool widgetTypeReadsCapsuleRadius(std::string_view type);

// Shared output selector matching used by monitor-scoped config and IPC selectors.
// Matches connector name exactly, or a word-boundary token within output description.
[[nodiscard]] bool outputMatchesSelector(const std::string& match, const WaylandOutput& output);

struct WallpaperMonitorOverride {
  std::string match;
  std::optional<bool> enabled;
  std::optional<ColorSpec> fillColor;
  std::optional<std::string> directory;
  std::optional<std::string> directoryLight;
  std::optional<std::string> directoryDark;

  bool operator==(const WallpaperMonitorOverride&) const = default;
};

struct WallpaperAutomationConfig {
  enum class Order : std::uint8_t {
    Random = 0,
    Alphabetical = 1,
    TimeOfDay = 2, // the four pictures below, by the sun (docs: wallpaper, "Time of day")
  };

  bool enabled = false;
  std::int32_t intervalSeconds = 1800;
  Order order = Order::Random;
  // A picture for each part of the day; an empty one shows the nearest that is set.
  std::string morning;
  std::string day;
  std::string evening;
  std::string night;

  bool operator==(const WallpaperAutomationConfig&) const = default;
};

struct WallpaperConfig {
  bool enabled = true;
  WallpaperFillMode fillMode = WallpaperFillMode::Crop;
  std::optional<ColorSpec> fillColor;
  std::vector<WallpaperTransition> transitions = {WallpaperTransition::Fade,    WallpaperTransition::Wipe,
                                                  WallpaperTransition::Disc,    WallpaperTransition::Stripes,
                                                  WallpaperTransition::Zoom,    WallpaperTransition::Honeycomb,
                                                  WallpaperTransition::Vortex,  WallpaperTransition::Pixel,
                                                  WallpaperTransition::Diamond, WallpaperTransition::Golden,
                                                  WallpaperTransition::Melt};
  bool transitionOnStartup = false;
  std::string directory;      // empty = XDG_PICTURES_DIR
  std::string directoryLight; // empty = directory
  std::string directoryDark;  // empty = directory
  bool perMonitorDirectories = false;
  WallpaperAutomationConfig automation;
  std::vector<WallpaperMonitorOverride> monitorOverrides;

  bool operator==(const WallpaperConfig&) const = default;
};

constexpr EnumOption<shell::ChromeHiding> kChromeHidings[] = {
    {shell::ChromeHiding::Never, "never", "settings.options.chrome-hide.never"},
    {shell::ChromeHiding::WhenCovered, "covered", "settings.options.chrome-hide.covered"},
    {shell::ChromeHiding::Always, "always", "settings.options.chrome-hide.always"},
};

struct NotesConfig {
  bool reminders = true; // a line with a day and a time notifies then

  bool operator==(const NotesConfig&) const = default;
};

enum class ClipboardAutoPasteMode : std::uint8_t {
  Off = 0,
  Auto = 1,
  CtrlV = 2,
  CtrlShiftV = 3,
  ShiftInsert = 4,
};

constexpr EnumOption<ClipboardAutoPasteMode> kClipboardAutoPasteModes[] = {
    {ClipboardAutoPasteMode::Off, "off", "common.states.off"},
    {ClipboardAutoPasteMode::Auto, "auto", "common.states.auto"},
    {ClipboardAutoPasteMode::CtrlV, "ctrl_v", "settings.options.clipboard.auto-paste.ctrl-v"},
    {ClipboardAutoPasteMode::CtrlShiftV, "ctrl_shift_v", "settings.options.clipboard.auto-paste.ctrl-shift-v"},
    {ClipboardAutoPasteMode::ShiftInsert, "shift_insert", "settings.options.clipboard.auto-paste.shift-insert"},
};

enum class PasswordMaskStyle : std::uint8_t {
  CircleFilled = 0,
  RandomIcons = 1,
};

constexpr EnumOption<PasswordMaskStyle> kPasswordMaskStyles[] = {
    {PasswordMaskStyle::CircleFilled, "default", "settings.options.shell.password-style.filled-circles"},
    {PasswordMaskStyle::RandomIcons, "random", "settings.options.shell.password-style.random-icons"},
};

enum class PanelPlacement : std::uint8_t {
  Attached = 0,
  Floating = 1,
};

constexpr EnumOption<PanelPlacement> kPanelPlacements[] = {
    {PanelPlacement::Attached, "attached", "settings.options.shell.panel-placement.attached"},
    {PanelPlacement::Floating, "floating", "settings.options.shell.panel-placement.floating"},
};

// Screen-anchor tokens for a floating panel's `<panel>_position`. "auto" keeps the
// panel bar-relative (the historical floating behavior); "center" reserves the
// screen center; the rest anchor to a screen edge/corner. Same vocabulary as the
// OSD/notification `position`.
constexpr std::string_view kPanelPositions[] = {"auto",          "center",      "top_left",     "top_center",
                                                "top_right",     "center_left", "center_right", "bottom_left",
                                                "bottom_center", "bottom_right"};

constexpr EnumOption<WallpaperFillMode> kWallpaperFillModes[] = {
    {WallpaperFillMode::Center, "center", "settings.options.wallpaper.fill.center"},
    {WallpaperFillMode::Crop, "crop", "settings.options.wallpaper.fill.crop"},
    {WallpaperFillMode::Fit, "fit", "settings.options.wallpaper.fill.fit"},
    {WallpaperFillMode::Stretch, "stretch", "settings.options.wallpaper.fill.stretch"},
    {WallpaperFillMode::Repeat, "repeat", "settings.options.wallpaper.fill.repeat"},
    {WallpaperFillMode::Span, "span", "settings.options.wallpaper.fill.span"},
};

constexpr EnumOption<WallpaperAutomationConfig::Order> kWallpaperAutomationOrders[] = {
    {WallpaperAutomationConfig::Order::Random, "random", "settings.options.wallpaper.order.random"},
    {WallpaperAutomationConfig::Order::Alphabetical, "alphabetical", "settings.options.wallpaper.order.alphabetical"},
    {WallpaperAutomationConfig::Order::TimeOfDay, "time-of-day", "settings.options.wallpaper.order.time-of-day"},
};

constexpr EnumOption<WallpaperTransition> kWallpaperTransitions[] = {
    {WallpaperTransition::Diamond, "diamond", "settings.options.wallpaper.transition.diamond"},
    {WallpaperTransition::Disc, "disc", "settings.options.wallpaper.transition.disc"},
    {WallpaperTransition::Fade, "fade", "settings.options.wallpaper.transition.fade"},
    {WallpaperTransition::Golden, "golden", "settings.options.wallpaper.transition.golden"},
    {WallpaperTransition::Honeycomb, "honeycomb", "settings.options.wallpaper.transition.honeycomb"},
    {WallpaperTransition::Melt, "melt", "settings.options.wallpaper.transition.melt"},
    {WallpaperTransition::Pixel, "pixel", "settings.options.wallpaper.transition.pixel"},
    {WallpaperTransition::Stripes, "stripes", "settings.options.wallpaper.transition.stripes"},
    {WallpaperTransition::Vortex, "vortex", "settings.options.wallpaper.transition.vortex"},
    {WallpaperTransition::Wipe, "wipe", "settings.options.wallpaper.transition.wipe"},
    {WallpaperTransition::Zoom, "zoom", "settings.options.wallpaper.transition.zoom"},
};

struct ShellConfig {
  using ShadowConfig = ShadowStyle;

  struct PanelConfig {
    PanelPlacement controlCenterPlacement = PanelPlacement::Floating;
    std::string launcherPosition = "center";
    std::int32_t floatingOffset = 8; // logical px gap between a floating/detached panel and the bar edge
    bool openNearClickControlCenter = true;

    bool operator==(const PanelConfig&) const = default;
  };

  struct MprisConfig {
    std::vector<std::string> blacklist;

    bool operator==(const MprisConfig&) const = default;
  };

  // Text copied from pictures (docs/copy-text.md); the apps read both through the Settings portal.
  struct PictureTextConfig {
    bool keepLineBreaks = true;
    bool selectInViewer = true;

    bool operator==(const PictureTextConfig&) const = default;
  };

  float cornerRadiusScale = 1.0F;
  bool borders = true;
  std::string lang; // empty = auto-detect from $LC_ALL/$LC_MESSAGES/$LANG
  std::string timeFormat = "{:%H:%M}";
  std::string dateFormat = "%A, %x";
  bool offlineMode = false;
  /// Bar name panels attach to when opened without a source bar (IPC, shortcuts, dock).
  /// Empty keeps per-source resolution (widget click bar, else first enabled bar).
  std::string panelAnchorBar;
  bool setupWizardEnabled = true;
  bool andromedaAudioProviderEnabled = false;
  bool andromedaOverviewCloseOnLaunchEnabled = false;
  bool polkitAgent = true;
  bool automountDrives = true;
  PasswordMaskStyle passwordMaskStyle = PasswordMaskStyle::CircleFilled;
  std::string avatarPath;
  bool settingsWindowTranslucent = true;
  bool appIconColorize = false;
  std::optional<ColorSpec> appIconColor;
  bool launchAppsAsSystemdServices = true;
  /// When false, disables Wayland clipboard integration (history panel, data-control binding, Input paste/copy hooks).
  bool clipboardEnabled = true;
  /// Maximum unpinned clipboard history entries retained (pinned entries are exempt).
  int clipboardHistoryMaxEntries = static_cast<int>(andromeda::config::kClipboardHistoryDefaultEntries);
  /// Disables per-app tracking and Control Center usage UI.
  bool screenTimeEnabled = false;
  bool sharedGlContext = true;
  bool disableMipmaps = false;
  ClipboardAutoPasteMode clipboardAutoPaste = ClipboardAutoPasteMode::Auto;
  std::string clipboardImageActionCommand;
  ShadowConfig shadow;
  PanelConfig panel;
  // The [shell.<name>] tables whose types belong to a feature.
  andromeda::config::FeatureValues features{"shell"};
  MprisConfig mpris;
  PictureTextConfig pictureText;
  ShellGreeterSyncConfig greeterSync;

  bool operator==(const ShellConfig&) const = default;
};

struct WeatherConfig {
  bool enabled = true;
  std::string unit = "metric";

  bool operator==(const WeatherConfig&) const = default;
};

enum class CalendarCredentialSource : std::uint8_t {
  SecretService = 0,
  File = 1,
};

struct CalendarConfig {
  // A single connected account. Google refresh tokens and Secret Service-backed CalDAV passwords
  // are not stored here. id must be [a-z0-9_] because it identifies durable credential records.
  struct Account {
    std::string id;
    std::string type; // "google" | "caldav" | "ics" | "vdir"
    std::string displayName;
    std::string color;                  // optional "#rrggbb" override
    std::string provider;               // "icloud" | "custom" (caldav only)
    std::string serverUrl;              // CalDAV discovery root (custom only; provider presets own theirs)
    std::string username;               // CalDAV login (caldav only)
    std::vector<std::string> calendars; // discovered collection ids; empty = all
    CalendarCredentialSource credentialSource = CalendarCredentialSource::SecretService; // CalDAV only
    std::string passwordFile;   // required for file-backed CalDAV credentials
    std::string clientCertFile; // optional mTLS client certificate, PEM (caldav only)
    std::string clientKeyFile;  // optional mTLS client key, PEM (caldav only)
    std::string path;           // directory path for vdir/local accounts

    bool operator==(const Account&) const = default;
  };

  // Event reminder notifications. Gated by CalendarConfig::enabled.
  struct Reminders {
    bool enabled = true;
    // Fallback lead for events that carry no reminder of their own. 0 = notify at event start.
    std::int32_t defaultLeadMinutes = 10;

    bool operator==(const Reminders&) const = default;
  };

  bool enabled = false;
  bool dedupeEvents = false; // collapse an occurrence that appears in more than one calendar, across accounts too
  Reminders reminders;
  std::vector<Account> accounts;

  bool operator==(const CalendarConfig&) const = default;
};

enum class BrightnessBackendPreference : std::uint8_t {
  Auto = 0,
  None = 1,
  Backlight = 2,
  Ddcutil = 3,
};

constexpr EnumOption<BrightnessBackendPreference> kBrightnessBackendPreferences[] = {
    {BrightnessBackendPreference::Auto, "auto", ""},
    {BrightnessBackendPreference::None, "none", ""},
    {BrightnessBackendPreference::Backlight, "backlight", ""},
    {BrightnessBackendPreference::Ddcutil, "ddcutil", ""},
};

struct BrightnessMonitorOverride {
  std::string match;
  std::optional<BrightnessBackendPreference> backend;
  std::optional<std::string> backlightDevice; // sysfs device name or path, e.g. "intel_backlight"
  std::optional<std::int32_t> ddcBus;         // DDC bus number, e.g. 6 for i2c-6
  std::optional<float> scheduledDay;          // 0..1, wins over BrightnessConfig::scheduledDay
  std::optional<float> scheduledNight;        // 0..1, wins over BrightnessConfig::scheduledNight

  bool operator==(const BrightnessMonitorOverride&) const = default;
};

struct BrightnessConfig {
  bool enableDdcutil = false;
  bool syncBrightnessOfAllMonitors = false;
  std::vector<std::string> ddcutilIgnoreMmids;
  std::vector<BrightnessMonitorOverride> monitorOverrides;
  float minimumBrightness = 0.0F;
  bool automatic = true; // built-in panels follow the ambient light sensor
  // Fades each display to its day or night level over 30 min after sunrise and sunset ([location] schedule).
  bool scheduled = false;
  float scheduledDay = 1.0F;
  float scheduledNight = 0.5F;

  bool operator==(const BrightnessConfig&) const = default;
};

struct NightLightConfig {
  // Day temperature must be higher than night temperature by at least this much.
  static constexpr std::int32_t kTemperatureMin = 1000;
  static constexpr std::int32_t kTemperatureMax = 10000;
  static constexpr std::int32_t kTemperatureGap = 100;

  bool enabled = false;
  bool force = false;
  std::int32_t dayTemperature = 6500;
  std::int32_t nightTemperature = 4000;
  bool adaptive = true; // the white point follows the ambient colour temperature; works with night light off

  bool operator==(const NightLightConfig&) const = default;
};

struct LocationConfig {
  // Single source of truth for "where am I". Resolution priority:
  //   auto_locate (GeoClue) -> address (geocoded).
  // When customSchedule is true, explicit sunset/sunrise times override coordinates.
  // Consumed by the weather service, night light, and theme auto mode.
  bool autoLocate = false;     // resolve coordinates from GeoClue
  std::string address;         // geocoded when auto_locate is off and this is non-empty
  bool customSchedule = false; // when true, use sunset/sunrise times instead of coordinates
  std::string sunset;          // HH:MM night start, used only when customSchedule is true
  std::string sunrise;         // HH:MM day start, used only when customSchedule is true

  bool operator==(const LocationConfig&) const = default;
};

enum class HookKind : std::uint8_t {
  Started = 0,
  WallpaperChanged,
  ColorsChanged,
  ThemeModeChanged,
  SessionLocked,
  SessionUnlocked,
  LoggingOut,
  Rebooting,
  ShuttingDown,
  WifiEnabled,
  WifiDisabled,
  BluetoothEnabled,
  BluetoothDisabled,
  BatteryCharging,
  BatteryDischarging,
  BatteryPlugged,
  BatteryPercentageChanged,
  PowerProfileChanged,
  Count
};

constexpr EnumOption<HookKind> kHookKinds[] = {
    {HookKind::Started, "started", ""},
    {HookKind::WallpaperChanged, "wallpaper_changed", ""},
    {HookKind::ColorsChanged, "colors_changed", ""},
    {HookKind::ThemeModeChanged, "theme_mode_changed", ""},
    {HookKind::SessionLocked, "session_locked", ""},
    {HookKind::SessionUnlocked, "session_unlocked", ""},
    {HookKind::LoggingOut, "logging_out", ""},
    {HookKind::Rebooting, "rebooting", ""},
    {HookKind::ShuttingDown, "shutting_down", ""},
    {HookKind::WifiEnabled, "wifi_enabled", ""},
    {HookKind::WifiDisabled, "wifi_disabled", ""},
    {HookKind::BluetoothEnabled, "bluetooth_enabled", ""},
    {HookKind::BluetoothDisabled, "bluetooth_disabled", ""},
    {HookKind::BatteryCharging, "battery_charging", ""},
    {HookKind::BatteryDischarging, "battery_discharging", ""},
    {HookKind::BatteryPlugged, "battery_plugged", ""},
    {HookKind::BatteryPercentageChanged, "battery_percentage_changed", ""},
    {HookKind::PowerProfileChanged, "power_profile_changed", ""},
};

static_assert(sizeof(kHookKinds) / sizeof(kHookKinds[0]) == static_cast<std::size_t>(HookKind::Count));

struct HooksConfig {
  std::array<std::vector<std::string>, static_cast<std::size_t>(HookKind::Count)> commands{};
  // [hooks.disabled] <event> = [commands]: rules switched off in Settings › Automation; they stay listed, not run.
  std::array<std::vector<std::string>, static_cast<std::size_t>(HookKind::Count)> disabled{};

  bool operator==(const HooksConfig&) const = default;
};

std::optional<HookKind> hookKindFromKey(std::string_view key);
std::string_view hookKindKey(HookKind kind);

enum class ThemeMode : std::uint8_t {
  Dark = 0,
  Light = 1,
  Auto = 2,
};

constexpr EnumOption<ThemeMode> kThemeModes[] = {
    {ThemeMode::Dark, "dark", "settings.options.theme.mode.dark"},
    {ThemeMode::Light, "light", "settings.options.theme.mode.light"},
    {ThemeMode::Auto, "auto", "common.states.auto"},
};

// Where the system accent comes from: the desktop theme, the wallpaper, or theme-overrides.toml [values.dark|light]
// accent. The shell sends the result to the compositor's "style" layer (appearance.accent).
enum class AccentSource : std::uint8_t {
  Theme = 0,
  Wallpaper = 1,
  Custom = 2,
};

constexpr EnumOption<AccentSource> kAccentSources[] = {
    {AccentSource::Theme, "theme", "settings.options.theme.accent-source.theme"},
    {AccentSource::Wallpaper, "wallpaper", "settings.options.theme.accent-source.wallpaper"},
    {AccentSource::Custom, "custom", "settings.options.theme.accent-source.custom"},
};

// Andromeda's own light/dark mode. `follow` tracks [theme].mode, which always drives apps
// (the GTK color scheme); the other values pin the shell independently.
enum class ShellThemeMode : std::uint8_t {
  Follow = 0,
  Dark = 1,
  Light = 2,
  Auto = 3,
};

constexpr EnumOption<ShellThemeMode> kShellThemeModes[] = {
    {ShellThemeMode::Follow, "follow", "settings.options.theme.shell-mode.follow"},
    {ShellThemeMode::Dark, "dark", "settings.options.theme.mode.dark"},
    {ShellThemeMode::Light, "light", "settings.options.theme.mode.light"},
    {ShellThemeMode::Auto, "auto", "common.states.auto"},
};

struct WallpaperFavorite {
  std::string path; // Expanded and normalized; the identity used for matching.
  // Path as written in config (may hold ~ or $VAR), written back on save; empty for favorites added at runtime.
  std::string configuredPath;
  std::optional<ThemeMode> themeMode;

  bool operator==(const WallpaperFavorite&) const = default;
};

struct ThemeConfig {
  ThemeMode mode = ThemeMode::Light; // the shell is the system scheme; another client changing it is adopted
  ShellThemeMode shellMode = ShellThemeMode::Follow;
  bool pureBlackDark = false;
  bool toolkitThemes = true; // GTK, Qt, KDE and fcitx5 colors from the design tokens (toolkit_theme_files)
  AccentSource accentSource = AccentSource::Theme;
  std::string desktopTheme; // desktop theme folder id; empty: the built-in tokens

  bool operator==(const ThemeConfig&) const = default;
};

// The theme mode Andromeda's own surfaces run in, still expressed as a ThemeMode so `auto`
// keeps resolving against the day/night schedule.
[[nodiscard]] constexpr ThemeMode shellThemeMode(const ThemeConfig& theme) noexcept {
  switch (theme.shellMode) {
  case ShellThemeMode::Dark:
    return ThemeMode::Dark;
  case ShellThemeMode::Light:
    return ThemeMode::Light;
  case ShellThemeMode::Auto:
    return ThemeMode::Auto;
  case ShellThemeMode::Follow:
    break;
  }
  return theme.mode;
}

struct Config {
  WallpaperConfig wallpaper;
  ShellConfig shell;
  WeatherConfig weather;
  CalendarConfig calendar;
  NotesConfig notes;
  BrightnessConfig brightness;
  NightLightConfig nightlight;
  LocationConfig location;
  andromeda::config::FeatureValues features{""}; // the features whose section is at the root
  HooksConfig hooks;
  ThemeConfig theme;
};
// Which top-level config sections changed across a reload. Default-constructed
// to all-true (conservative: "assume everything changed") so any path that does
// not compute a precise diff still fans the reload out to every subscriber.
struct ConfigChangeSet {
  bool wallpaper = true;
  bool shell = true;
  bool weather = true;
  bool calendar = true;
  bool notes = true;
  bool brightness = true;
  bool nightlight = true;
  bool location = true;
  andromeda::config::FeatureChanges features; // the features that own their settings, at the root or in [shell]
  bool hooks = true;
  bool theme = true;

  // The config before this reload and the one in effect; `before` is null when everything counts as changed.
  std::shared_ptr<const Config> before = nullptr;
  const Config* after = nullptr;

  // Throws std::logic_error when no feature declares `Settings`.
  template <typename Settings> [[nodiscard]] bool changed() const { return features.changed<Settings>(); }
  // Whether `select` gives another value than before. It returns a std::tie of members, so nothing is copied.
  template <typename Select> [[nodiscard]] bool changed(Select select) const {
    return before == nullptr || select(*before) != select(*after);
  }
};

// Per-section diff using the same comparison semantics as configEqual()
// (widgets/desktop widgets get their specialized comparators). Implemented
// in config_overrides.cpp alongside those comparators.
[[nodiscard]] ConfigChangeSet computeConfigChangeSet(const Config& prev, const Config& next);
