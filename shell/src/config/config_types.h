#pragma once

#include "config/color_spec.h"
#include "config/config_limits.h"
#include "config/widget_setting_value.h"
#include "core/input/key_chord.h"
#include "core/input/keybind_matcher.h"
#include "render/core/wallpaper_types.h"
#include "shell/chrome_hiding.h"
#include "shell/desktop/widget_grid.h"
#include "ui/shadow_style.h"
#include "ui/style.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

struct WaylandOutput;

// Direction hidden accordion members unfold relative to the always-visible first member, along the
// bar lane's main axis.
enum class BarAccordionDirection : std::uint8_t { End = 0, Start = 1 };

// A capsule group: an ordered set of member widgets sharing one capsule + style. `id` is opaque and
// auto-generated. A group appears in a bar lane as a single token (see makeCapsuleGroupToken); its
// members live inside the group, not loose in the lane.
struct BarCapsuleGroupStyle {
  std::string id;
  std::vector<std::string> members; // ordered member widget references
  bool enabled = true;
  ColorSpec fill = colorSpecFromRole(ColorRole::Fill2);
  // True when `border` is explicitly present (empty value = no outline); mirrors bar/widget border semantics.
  bool borderSpecified = false;
  std::optional<ColorSpec> border;
  // Outline thickness in logical pixels before content-scale; only drawn when `border` is set.
  float borderWidth = Style::borderWidth;
  std::optional<ColorSpec> foreground;
  float padding = Style::barCapsuleInsetSymbol;
  std::optional<float> radius;
  float opacity = 1.0F;
  // Collapse the group to its first member; hovering the capsule reveals the rest inline.
  bool accordion = false;
  BarAccordionDirection accordionDirection = BarAccordionDirection::End;
  // Hover time in milliseconds before unfolding starts; unset/0 reacts at once.
  std::optional<std::int32_t> accordionDelayMs;
  // Hovering any member lights the whole capsule (Windows 11 quick-settings group), not only that member.
  bool hoverAsOne = false;
  // Gap between members inside the capsule, in logical pixels; unset inherits the bar's widget_spacing.
  std::optional<std::int32_t> widgetSpacing;

  bool operator==(const BarCapsuleGroupStyle&) const = default;
};

// A lane entry referencing a capsule group is the literal "group:" prefix + the group id. The colon
// cannot appear in a widget instance id, so group tokens never collide with widget references.
inline constexpr std::string_view kCapsuleGroupTokenPrefix = "group:";
[[nodiscard]] bool isCapsuleGroupToken(std::string_view laneEntry);
[[nodiscard]] std::string capsuleGroupTokenId(std::string_view laneEntry);
[[nodiscard]] std::string makeCapsuleGroupToken(std::string_view groupId);

struct BarMonitorOverride {
  std::string match;
  std::optional<std::string> position;
  std::optional<bool> enabled;
  std::optional<shell::ChromeHiding> hide;
  std::optional<std::int32_t> thickness;
  std::optional<bool> compositorBlur;
  std::optional<float> borderWidth;
  std::optional<std::int32_t> radiusTopLeft;
  std::optional<std::int32_t> radiusTopRight;
  std::optional<std::int32_t> radiusBottomLeft;
  std::optional<std::int32_t> radiusBottomRight;
  std::optional<std::int32_t> marginEnds;         // inset from each end of the bar along its main axis
  std::optional<std::int32_t> marginEdge;         // distance from the nearest screen edge (floats the bar when > 0)
  std::optional<std::int32_t> padding;            // main-axis padding from bar edges to start/end sections
  std::optional<std::int32_t> widgetSpacing;      // gap between widgets within a section
  std::optional<bool> shadow;                     // use the global shell shadow on this bar
  std::optional<float> capsuleThickness;          // capsule cross-size as a fraction of bar thickness
  std::optional<float> scale;
  std::optional<std::vector<std::string>> startWidgets;
  std::optional<std::vector<std::string>> centerWidgets;
  std::optional<std::vector<std::string>> endWidgets;
  std::optional<std::vector<BarCapsuleGroupStyle>> widgetCapsuleGroups;
  std::optional<double> widgetCapsuleRadius;
  std::optional<bool> showTooltip;

  bool operator==(const BarMonitorOverride&) const = default;
};

struct BarConfig {
  // Gesture -> action bindings applied to every widget on this bar, overriding widget-type
  // defaults and overridden in turn by `[widget.<name>.actions]`. See widget_action.h.
  std::unordered_map<std::string, std::string> actions;
  std::string name = "default";
  std::string position = "top";
  bool enabled = true;
  shell::ChromeHiding hide = shell::ChromeHiding::Never;
  // Not a config key: `bar-layer-set` (IPC) sets top | overlay | auto (Overlay while an attached panel is open).
  std::string layer = "top";
  std::int32_t thickness = static_cast<std::int32_t>(Style::barThicknessDefault);
  // A fixed body alpha that ignores Glass Tint (board desktop-layouts.html section 1: the near-opaque Windows
  // taskbar); 0 on a full bar leaves no surface (the macOS menu bar); unset = glass.
  std::optional<float> solidOpacity;
  bool compositorBlur = true;
  bool islands = true; // one floating pill per section instead of one full-length background
  float borderWidth = 0.0F;
  std::int32_t radiusTopLeft = static_cast<std::int32_t>(Tokens::radiusR20);
  std::int32_t radiusTopRight = static_cast<std::int32_t>(Tokens::radiusR20);
  std::int32_t radiusBottomLeft = static_cast<std::int32_t>(Tokens::radiusR20);
  std::int32_t radiusBottomRight = static_cast<std::int32_t>(Tokens::radiusR20);
  std::int32_t marginEnds = 100;       // inset from each end of the bar along its main axis
  std::int32_t marginEdge = 8;         // distance from the nearest screen edge (floats the bar when > 0)
  std::int32_t padding = 14;           // main-axis padding from bar edges to start/end sections
  std::int32_t paddingEnd = -1;        // padding at the trailing end; -1 uses `padding`
  std::int32_t widgetSpacing = 6;      // gap between widgets within a section
  bool shadow = true;                  // use the global shell shadow
  float capsuleThickness = 0.76F; // capsule cross-size as a fraction of bar thickness
  float scale = 1.0F;             // content scale multiplier for glyphs and text
  // The design reference's islands (docs/design-system.md "Bar islands"); the center is the live activity's place.
  std::vector<std::string> startWidgets = {"active_window", "workspaces"};
  std::vector<std::string> centerWidgets = {};
  std::vector<std::string> endWidgets = {"network", "volume", "battery", "clock"};
  std::vector<BarCapsuleGroupStyle> widgetCapsuleGroups;
  // Capsule corner radius in logical pixels before content-scale; unset means automatic pill radius.
  std::optional<double> widgetCapsuleRadius;
  // Default for the per-widget `show_tooltip`; widgets on this bar show hover tooltips unless overridden.
  bool showTooltip = true;
  std::vector<BarMonitorOverride> monitorOverrides;

  bool operator==(const BarConfig&) const = default;
};

enum class SessionActionButtonVariant : std::uint8_t {
  Default,
  Primary,
  Secondary,
  Destructive,
  Outline,
  Ghost,
};

struct SessionPanelActionConfig {
  // "lock" | "lock_down" | "logout" | "suspend" | "lock_and_suspend" | "reboot" | "reboot_uefi" | "shutdown" | "hibernate" |
  // "suspend_then_hibernate" | "command"
  std::string action;
  bool enabled = true;
  // When set, runs via `process::runAsync` (shell string) instead of the built-in handler.
  std::optional<std::string> command = std::nullopt;
  std::optional<std::string> label = std::nullopt;
  std::optional<std::string> glyph = std::nullopt;
  SessionActionButtonVariant variant = SessionActionButtonVariant::Default;
  std::optional<KeyChord> shortcut = std::nullopt;
  // Lock-screen trigger. Never a text-producing key: the password field owns those.
  std::optional<KeyChord> lockscreenShortcut = std::nullopt;

  bool operator==(const SessionPanelActionConfig&) const = default;
};

struct ShellSessionConfig {
  std::vector<SessionPanelActionConfig> actions;
  // Optional overrides for built-in session power commands. Empty = auto-detect at runtime.
  struct ShellSessionPowerConfig {
    // Shell strings run with `/bin/sh -lc` (shell=True).
    // When unset, Noctalia tries a prioritized backend list (systemd/logind/privileged helpers).
    std::optional<std::string> suspend;
    std::optional<std::string> reboot;
    std::optional<std::string> shutdown;
    std::optional<std::string> hibernate;
    std::optional<std::string> suspendThenHibernate;

    bool operator==(const ShellSessionPowerConfig&) const = default;
  } power;

  bool operator==(const ShellSessionConfig&) const = default;
};

struct ShellGreeterSyncConfig {
  // Optional shell prefix before the apply helper and staging directory. Legacy
  // sync accepts the configured escalator directly. Secure sync also appends
  // --sync, so that prefix must ultimately invoke pkexec to provide PKEXEC_UID.
  // Empty selects the protocol's default escalator.
  std::string privilegeCommand;
  bool autoSync = true;

  bool operator==(const ShellGreeterSyncConfig&) const = default;
};

struct IdleBehaviorConfig {
  std::string name;
  bool enabled = true;
  double timeoutSeconds = 0.0;
  /// lock | dim | screen_off | suspend | lock_and_suspend | hibernate | command (custom shell strings)
  std::string action;
  std::string command;
  std::string resumeCommand;
  /// When `action` is `suspend`, lock the session before running suspend so lock surfaces are ready (recommended).
  bool lockBeforeSuspend = true;
  /// Shorter timeout (seconds) applied only while the session is locked; 0 = always use timeoutSeconds.
  double lockedTimeoutSeconds = 0.0;
  /// any | battery | ac: the behavior runs only while the machine is on that power source.
  std::string power = "any";

  bool operator==(const IdleBehaviorConfig&) const = default;
};

struct NotificationFilterConfig {
  std::string name;
  bool enabled = true;
  /// Case-insensitive token matched against app name (exact/substring), desktop entry, or category.
  std::string match;
  /// Optional regular expression matched against the notification summary or body.
  std::string matchContent;
  bool showToast = true;
  bool saveHistory = true;
  bool playSound = true;
  bool bypassDnd = false;
  bool allowPermanent = true;
  std::optional<std::int32_t> overrideDuration;
  /// Empty = allow low, normal, and critical. Otherwise only listed urgencies pass this filter.
  std::vector<std::string> allowedUrgencies;

  bool operator==(const NotificationFilterConfig&) const = default;
};

// [notification.focus_trigger.<name>] (docs/focus.md §1): what turns a Focus on without the user. Without `focus` a
// table named after a Focus turns on that one.
struct FocusTriggerConfig {
  std::string name;
  std::string focus;
  std::string kind = "schedule"; // schedule | fullscreen | screencast | output | wifi
  std::vector<std::string> days; // "sun".."sat"; empty: every day
  std::string start;             // "HH:MM", local time
  std::string end;               // "HH:MM"; at or before start: ends the next day
  std::string match;             // fullscreen app id (empty: any), output connector, or Wi-Fi SSID

  bool operator==(const FocusTriggerConfig&) const = default;
};

// [notification.focus.<id>] (docs/focus.md §1 Focus filters): who and what may break through a Focus, and how it
// changes the desktop while it is on. The changes sit on top of the user's settings and never rewrite them.
struct FocusFilterConfig {
  std::string name;              // the Focus id
  std::string wallpaper;         // image path; empty: the user's wallpaper
  std::string scheme;            // "light" | "dark"; empty: the user's scheme
  std::vector<std::string> bars; // names of the bars that show; empty: the user's bars
  bool hideBadges = false;       // no dock unread badge for apps the Focus holds
  std::vector<std::string> apps; // desktop ids that break through
  std::string calls;             // phone calls: "everyone" | "contacts" | "nobody"; empty: everyone
  bool repeatedCalls = true;     // the same caller twice in 3 minutes breaks through
  bool timeSensitive = true;     // critical notifications and alarms break through

  bool operator==(const FocusFilterConfig&) const = default;
};

struct IdleConfig {
  std::vector<IdleBehaviorConfig> behaviors;
  // The presence sensor (System1 Sensors.ClaimPresence): "off", "dim", or "lock" (dim, then lock leaveDelaySeconds
  // later) when you leave; wake a blanked screen when you come back within a minute.
  std::string onLeave = "off";
  bool wakeOnApproach = false;
  int leaveDelaySeconds = 30;
  /// Block logind handle-lid-switch so apps stay awake when the laptop lid is closed.
  bool keepAwakeOnLid = false;

  bool operator==(const IdleConfig&) const = default;
};

[[nodiscard]] std::vector<SessionPanelActionConfig> defaultSessionPanelActions();
[[nodiscard]] std::vector<IdleBehaviorConfig> defaultIdleBehaviors();

enum class IdleActionKind : std::uint8_t {
  None = 0,
  Command,
  Lock,
  ScreenOff,
  ScreenOn,
  Dim,
  Undim,
  Suspend,
  LockAndSuspend,
  Hibernate,
};

struct IdleActionRequest {
  IdleActionKind kind = IdleActionKind::None;
  std::string command;
  bool lockBeforeSuspend = true;

  bool operator==(const IdleActionRequest&) const = default;
};

struct ResolvedIdleBehavior {
  IdleActionRequest idleAction;
  IdleActionRequest resumeAction;
  std::string resumeCommand;

  bool operator==(const ResolvedIdleBehavior&) const = default;
};

void normalizeIdleBehaviorAction(IdleBehaviorConfig& behavior);
[[nodiscard]] ResolvedIdleBehavior resolveIdleBehaviorActions(const IdleBehaviorConfig& behavior);

[[nodiscard]] std::vector<KeyChord> defaultKeybindSet(KeybindAction action);

using ConfigOverrideValue = std::variant<
    bool, std::int64_t, double, std::string, std::vector<std::string>,
    std::vector<SessionPanelActionConfig>, std::vector<IdleBehaviorConfig>, std::vector<NotificationFilterConfig>,
    std::vector<BarCapsuleGroupStyle>>;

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

// Optional rounded “capsule” behind a bar widget (see `[widget.*] capsule_*` in CONFIG.md).
// Corner shape and edge softness are fixed in the shell code; padding, radius, and border width are configurable.
struct WidgetBarCapsuleSpec {
  bool enabled = false;
  ColorSpec fill = colorSpecFromRole(ColorRole::Fill2);
  // Opaque group ID (auto-generated). Adjacent widgets in the same section with the same non-empty ID share one
  // shell and inherit the group's `BarCapsuleGroupStyle`.
  std::string group;
  // Set only when `capsule_border` is present and non-empty in config; otherwise no outline.
  std::optional<ColorSpec> border;
  // Outline thickness in logical pixels before content-scale (see `capsule_border_width` / bar default).
  float borderWidth = Style::borderWidth;
  // Icon + primary label color when the capsule is visible; unset = widget defaults.
  std::optional<ColorSpec> foreground;
  // Inner padding in logical pixels before content-scale (see `capsule_padding` / bar default).
  float padding = Style::barCapsuleInsetSymbol;
  // Corner radius in logical pixels before content-scale; unset means automatic pill radius.
  std::optional<float> radius;
  // Capsule background opacity multiplier (0.0–1.0).
  float opacity = 1.0F;
  bool hoverHighlight = true;
  bool hoverAsOne = false;
  // Accordion mode (capsule groups only): collapse to the first member; hover expands.
  bool accordion = false;
  BarAccordionDirection accordionDirection = BarAccordionDirection::End;
  // Accordion hover time in milliseconds before unfolding starts; unset/0 reacts at once.
  std::optional<float> accordionDelayMs;
  // Gap between group members; unset inherits the bar's widget_spacing. Meaningless for single widgets.
  std::optional<float> widgetSpacing;

  bool operator==(const WidgetBarCapsuleSpec&) const = default;
};

struct CommonWidgetOptions {
  bool enabled = true;
  bool interactive = true;
  float contentScale = 1.0F;
  bool showTooltip = true;
  std::optional<ColorSpec> color;
  WidgetBarCapsuleSpec capsule;
  bool enableScroll = true;
};

struct WidgetConfig {
  std::string type; // widget type (e.g. "clock", "spacer"); defaults to the entry name
  std::unordered_map<std::string, WidgetSettingValue> settings;
  std::unordered_map<std::string, std::unordered_map<std::string, std::string>> tables;

  [[nodiscard]] const WidgetSettingValue* findSetting(const std::string& key) const;
  [[nodiscard]] std::string getString(const std::string& key, const std::string& fallback = {}) const;
  [[nodiscard]] std::vector<std::string>
  getStringList(const std::string& key, const std::vector<std::string>& fallback = {}) const;
  [[nodiscard]] std::int64_t getInt(const std::string& key, std::int64_t fallback = 0) const;
  [[nodiscard]] double getDouble(const std::string& key, double fallback = 0.0) const;
  [[nodiscard]] bool getBool(const std::string& key, bool fallback = false) const;
  [[nodiscard]] ColorSpec
  getColorSpec(const std::string& key, const ColorSpec& fallback, std::string_view context = {}) const;
  [[nodiscard]] std::optional<ColorSpec>
  getOptionalColorSpec(const std::string& key, std::string_view context = {}) const;
  [[nodiscard]] std::unordered_map<std::string, std::string>
  getStringMap(const std::string& key, const std::unordered_map<std::string, std::string>& fallback = {}) const;
  [[nodiscard]] bool hasSetting(const std::string& key) const;

  bool operator==(const WidgetConfig&) const = default;
};

// Merges `[bar.*]` capsule defaults with `[widget.*]` overrides (see CONFIG.md). Size/style fields such as
// `radius` are populated even when `enabled` is false so widgets can reuse capsule styling internally.
[[nodiscard]] WidgetBarCapsuleSpec resolveWidgetBarCapsuleSpec(const BarConfig& bar, const WidgetConfig* widget);
// The types that round their own pills and groups with `widget.<name>.capsule_radius`.
[[nodiscard]] bool widgetTypeReadsCapsuleRadius(std::string_view type);
[[nodiscard]] CommonWidgetOptions resolveCommonWidgetOptions(
    const BarConfig& bar, const WidgetConfig* widget, std::string_view widgetType, float barScale
);

// Returns the group for `id` on this bar, or nullptr if `id` is empty or unregistered.
[[nodiscard]] const BarCapsuleGroupStyle* findBarCapsuleGroupStyle(const BarConfig& bar, const std::string& id);

// Builds the capsule spec a group's member widgets render with (style taken from the group).
[[nodiscard]] WidgetBarCapsuleSpec capsuleSpecFromGroup(const BarConfig& bar, const BarCapsuleGroupStyle& group);

// Group ids the scope's lanes reference. A monitor override with no capsule_group of its own reads
// the bar's array, so its lanes belong to the bar scope's reference set.
[[nodiscard]] std::set<std::string> capsuleGroupRefsForBarScope(const BarConfig& bar);
[[nodiscard]] std::set<std::string>
capsuleGroupRefsForMonitorScope(const BarConfig& bar, const BarMonitorOverride& monitorOverride);

// Rebuilds an overriding capsule_group array against the config-file array, in file order: an
// overridden group keeps its edited style, a file group the lanes reference again comes back, and a
// GUI-created group survives only while a lane still references it (nothing can reach it otherwise).
[[nodiscard]] std::vector<BarCapsuleGroupStyle> reconcileCapsuleGroups(
    const std::vector<BarCapsuleGroupStyle>& current, const std::vector<BarCapsuleGroupStyle>& base,
    const std::set<std::string>& referenced
);
[[nodiscard]] float
resolveWidgetContentScale(float barScale, const WidgetConfig* widget, std::string_view context = "widget.scale");

// Shared output selector matching used by monitor-scoped config and IPC selectors.
// Matches connector name exactly, or a word-boundary token within output description.
[[nodiscard]] bool outputMatchesSelector(const std::string& match, const WaylandOutput& output);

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
  // centered | glance | split | minimal | custom
  std::string layout = "centered";
  // hidden: app + count only, and "Incoming call" without the caller; shown: full content.
  std::string notificationContent = "hidden";
  // Shown under the account, for example a phone number to call if found.
  std::string ownerMessage;
  // The Andromeda logo above the clock (shell/auth/logo_mark.h). It comes to life on the login screen and after waking
  // from sleep, and is still on every other lock.
  bool logo = true;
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
  std::string clockStyle = "classic";
  std::string clockSize;
  bool clockSeconds = false;
  // Font axes of the clock (clock_style.h ClockAxisValues): 0 (round -1) = the style's own value; slant in degrees.
  int clockWeight = 0;
  int clockWidth = 0;
  int clockRound = -1;
  int clockSlant = 0;
  // solid | glass | tint
  std::string clockMaterial = "solid";
  // white | accent | wallpaper | gradient
  std::string clockColor = "white";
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
  // Per display: connector name -> image path; wins over `wallpaper` on that display.
  std::unordered_map<std::string, std::string> wallpaperOutputs;

  bool operator==(const LockscreenConfig&) const = default;
};

[[nodiscard]] inline bool isLockScreenEnabled(const LockscreenConfig& lockscreen) noexcept {
  return lockscreen.enabled;
}

[[nodiscard]] inline bool shouldLockBeforeSuspend(const LockscreenConfig& lockscreen) noexcept {
  return lockscreen.enabled && lockscreen.lockBeforeSuspend;
}

[[nodiscard]] inline bool shouldLockAfterScreenOff(const LockscreenConfig& lockscreen) noexcept {
  return lockscreen.enabled && lockscreen.lockAfterScreenOff;
}

template <typename T> struct EnumOption {
  T value;
  std::string_view key;
  std::string_view labelKey;
};

template <typename T, std::size_t N>
constexpr std::optional<T> enumFromKey(const EnumOption<T> (&options)[N], std::string_view key) {
  for (const auto& opt : options) {
    if (opt.key == key) {
      return opt.value;
    }
  }
  return std::nullopt;
}

template <typename T, std::size_t N> constexpr std::string_view enumToKey(const EnumOption<T> (&options)[N], T value) {
  for (const auto& opt : options) {
    if (opt.value == value) {
      return opt.key;
    }
  }
  return {};
}

constexpr EnumOption<BarAccordionDirection> kBarAccordionDirections[] = {
    {BarAccordionDirection::End, "end", "settings.options.accordion-direction.end"},
    {BarAccordionDirection::Start, "start", "settings.options.accordion-direction.start"},
};

enum class DockEdge : std::uint8_t {
  Top = 0,
  Bottom = 1,
  Left = 2,
  Right = 3,
};

constexpr EnumOption<DockEdge> kDockEdges[] = {
    {DockEdge::Top, "top", "settings.options.edge.top"},
    {DockEdge::Bottom, "bottom", "settings.options.edge.bottom"},
    {DockEdge::Left, "left", "settings.options.edge.left"},
    {DockEdge::Right, "right", "settings.options.edge.right"},
};

// Where the dock lives: a pill in the panel, or a dock of its own at `position`. Auto takes the panel when that stands
// at the bottom, where a second row would only cost room (dock_panel.h).
enum class DockPlace : std::uint8_t {
  Auto = 0,
  Panel = 1,
  Edge = 2,
};

constexpr EnumOption<DockPlace> kDockPlaces[] = {
    {DockPlace::Auto, "auto", "settings.options.dock-place.auto"},
    {DockPlace::Panel, "panel", "settings.options.dock-place.panel"},
    {DockPlace::Edge, "edge", "settings.options.dock-place.edge"},
};

enum class DockLauncherPosition : std::uint8_t {
  None = 0,
  Start = 1,
  End = 2,
};

constexpr EnumOption<shell::ChromeHiding> kChromeHidings[] = {
    {shell::ChromeHiding::Never, "never", "settings.options.chrome-hide.never"},
    {shell::ChromeHiding::WhenCovered, "covered", "settings.options.chrome-hide.covered"},
    {shell::ChromeHiding::Always, "always", "settings.options.chrome-hide.always"},
};

constexpr EnumOption<DockLauncherPosition> kDockLauncherPositions[] = {
    {DockLauncherPosition::None, "none", "settings.options.dock-launcher-position.none"},
    {DockLauncherPosition::Start, "start", "settings.options.dock-launcher-position.start"},
    {DockLauncherPosition::End, "end", "settings.options.dock-launcher-position.end"},
};

struct DockMonitorOverride {
  // tableName is the TOML subtable key; match may be overridden explicitly.
  std::string tableName;
  std::string match;
  std::optional<bool> enabled;
  std::optional<DockPlace> place;
  std::optional<DockEdge> position;
  std::optional<bool> activeMonitorOnly;
  std::optional<std::int32_t> iconSize;
  std::optional<bool> compositorBlur;
  std::optional<std::int32_t> radius;
  std::optional<bool> showRunning;
  std::optional<shell::ChromeHiding> hide;
  std::optional<bool> magnification;
  std::optional<float> magnificationScale;
  std::optional<bool> showDots;
  std::optional<bool> runningBar;
  std::optional<bool> showTrash;
  std::optional<bool> showStacks;
  std::optional<DockLauncherPosition> launcherPosition;
  std::optional<std::string> launcherIcon;
  std::optional<std::vector<std::string>> pinned;

  bool operator==(const DockMonitorOverride&) const = default;
};

struct DockConfig {
  bool enabled = true;
  DockPlace place = DockPlace::Auto;
  DockEdge position = DockEdge::Bottom;
  bool activeMonitorOnly = false;    // render only on preferred active output
  std::int32_t iconSize = static_cast<std::int32_t>(Tokens::componentDockIcon);      // icon size in pixels (before ui_scale)
  bool compositorBlur = true;
  std::int32_t radius = static_cast<std::int32_t>(Tokens::componentDockRadius);          // dock background corner radius
  bool showRunning = true;             // also show running apps not in pinned list
  shell::ChromeHiding hide = shell::ChromeHiding::Never;
  bool magnification = true;        // magnify icons near the pointer (macOS-style)
  float magnificationScale = 1.45F; // max icon scale multiplier at the pointer center
  bool showDots = false;            // show optional running window dots below app icons
  bool runningBar = true;           // short bar under running apps; hidden while show_dots is on
  bool showTrash = true;            // Trash cell after the last item
  bool showStacks = true;           // Shelf after the apps
  DockLauncherPosition launcherPosition = DockLauncherPosition::Start;
  std::string launcherIcon = "grain";         // Tabler glyph name
  // The desktop's own apps: Settings ships with the shell; Files and Terminal with the andromeda package.
  std::vector<std::string> pinned = {"dev.andromeda.Files", "dev.andromeda.Terminal", "dev.andromeda.Settings"};
  std::vector<DockMonitorOverride> monitorOverrides;
  float scale = 1.0F; // resolved accessibility.ui_scale for fixed-size marks; not a config key
  bool operator==(const DockConfig&) const = default;
};

[[nodiscard]] DockConfig resolveDockMonitorOverride(const DockConfig& base, const DockMonitorOverride& override);
[[nodiscard]] BarConfig resolveBarMonitorOverride(const BarConfig& base, const BarMonitorOverride& ovr);

struct DesktopWidgetsGridState {
  bool visible = true;
  std::int32_t cellSize = 16;
  std::int32_t majorInterval = 4;

  bool operator==(const DesktopWidgetsGridState&) const = default;
};

struct DesktopWidgetState {
  std::string id;
  std::string type = "clock";
  std::string outputName;
  float cx = 0.0F;
  float cy = 0.0F;
  // Logical output size the position was last stored against. Zero denotes a
  // legacy position whose reference size has not been recorded yet.
  float placementWidth = 0.0F;
  float placementHeight = 0.0F;
  // Box size of the widget's grid tile, in logical px. 0 means "unsized": the tile
  // auto-fits the content's natural size. Resizing in the editor sets explicit values.
  float boxWidth = 0.0F;
  float boxHeight = 0.0F;
  float rotationRad = 0.0F;
  bool flipX = false;
  bool flipY = false;
  bool enabled = true;
  std::unordered_map<std::string, WidgetSettingValue> settings;

  bool operator==(const DesktopWidgetState&) const = default;
};

// A desktop widget not yet on the grid: its centre on a screen of the stored logical size (0: size not stored).
struct OldPlace {
  float cx = 0.0F;
  float cy = 0.0F;
  float screenWidth = 0.0F;
  float screenHeight = 0.0F;
  float boxWidth = 0.0F;
  float boxHeight = 0.0F;

  bool operator==(const OldPlace&) const = default;
};

struct GridSpot {
  desktop_widgets::GridSpan size;
  desktop_widgets::GridPlace place;
  // Where the user put a widget that a smaller screen had to relocate.
  std::optional<desktop_widgets::GridPlace> home = std::nullopt;

  bool operator==(const GridSpot&) const = default;
};

using DesktopSpot = std::variant<OldPlace, GridSpot>;

struct GridWidgetState {
  std::string id;
  std::string type = "clock";
  std::string outputName;
  bool enabled = true;
  std::unordered_map<std::string, WidgetSettingValue> settings;
  DesktopSpot spot;

  bool operator==(const GridWidgetState&) const = default;
};

inline constexpr std::int32_t kDesktopWidgetsSchemaVersion = 3;

enum class DesktopIconsCorner : std::uint8_t { TopLeft, TopRight };

constexpr EnumOption<DesktopIconsCorner> kDesktopIconsCorners[] = {
    {DesktopIconsCorner::TopLeft, "top_left", "settings.options.corner.top-left"},
    {DesktopIconsCorner::TopRight, "top_right", "settings.options.corner.top-right"},
};

// Desktop icons (DL3, .agent/DESIGN.md "Desktop icons"): ~/Desktop on the wallpaper. The macOS and Windows desktop
// layouts turn them on; the column starts at their corner.
struct DesktopIconsConfig {
  bool enabled = true;
  DesktopIconsCorner startCorner = DesktopIconsCorner::TopLeft;
  std::int32_t iconSize = 64;
  bool stacks = false; // Use Stacks: files grouped by kind (FILES-UI-SPEC §20)
  bool snapToGrid = true; // off: an icon stays where it is dropped

  bool operator==(const DesktopIconsConfig&) const = default;
};

struct DesktopWidgetsConfig {
  bool enabled = true;
  std::int32_t schemaVersion = kDesktopWidgetsSchemaVersion;
  DesktopWidgetsGridState grid;
  std::vector<GridWidgetState> widgets;

  bool operator==(const DesktopWidgetsConfig&) const = default;
};

struct LockscreenWidgetsConfig {
  bool enabled = false;
  std::int32_t schemaVersion = 2;
  DesktopWidgetsGridState grid;
  std::vector<DesktopWidgetState> widgets;

  bool operator==(const LockscreenWidgetsConfig&) const = default;
};

struct OsdConfig {
  bool enabled = true; // master gate for all OSD popups

  bool operator==(const OsdConfig&) const = default;
};

struct NotesConfig {
  bool reminders = true; // a line with a day and a time notifies then

  bool operator==(const NotesConfig&) const = default;
};

struct NotificationConfig {
  bool enableDaemon = true;
  bool showAppName = true;
  bool keepDismissedInHistory = true;
  int historyRetentionHours = 0;

  std::vector<NotificationFilterConfig> filters;
  std::vector<FocusTriggerConfig> focusTriggers;
  std::vector<FocusFilterConfig> focusFilters;

  bool operator==(const NotificationConfig&) const = default;
};

constexpr EnumOption<SessionActionButtonVariant> kSessionActionButtonVariants[] = {
    {SessionActionButtonVariant::Default, "default", "settings.session-actions.variant.default"},
    {SessionActionButtonVariant::Primary, "primary", "settings.session-actions.variant.primary"},
    {SessionActionButtonVariant::Secondary, "secondary", "settings.session-actions.variant.secondary"},
    {SessionActionButtonVariant::Destructive, "destructive", "settings.session-actions.variant.destructive"},
    {SessionActionButtonVariant::Outline, "outline", "settings.session-actions.variant.outline"},
    {SessionActionButtonVariant::Ghost, "ghost", "settings.session-actions.variant.ghost"},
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

// Default skin tone of emoji that have tones (Fitzpatrick 1-2 .. 6); None keeps the yellow default.
enum class EmojiSkinTone : std::uint8_t {
  None = 0,
  Light = 1,
  MediumLight = 2,
  Medium = 3,
  MediumDark = 4,
  Dark = 5,
};

constexpr EnumOption<EmojiSkinTone> kEmojiSkinTones[] = {
    {EmojiSkinTone::None, "none", "settings.options.emoji-tone.none"},
    {EmojiSkinTone::Light, "light", "settings.options.emoji-tone.light"},
    {EmojiSkinTone::MediumLight, "medium_light", "settings.options.emoji-tone.medium-light"},
    {EmojiSkinTone::Medium, "medium", "settings.options.emoji-tone.medium"},
    {EmojiSkinTone::MediumDark, "medium_dark", "settings.options.emoji-tone.medium-dark"},
    {EmojiSkinTone::Dark, "dark", "settings.options.emoji-tone.dark"},
};

enum class StorageKeySource : std::uint8_t {
  SecretService = 0,
  File = 1,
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

// One config-driven dmenu-style launcher entry. The provider runs `command`, splits
// its stdout into newline-separated candidates, and on activation either runs `exec`
// (with {selection}/{query} substituted) or copies the selection to the clipboard.
struct DmenuEntryConfig {
  // Canonical flat identifier; the [shell.launcher.dmenu.entry.<id>] table key. Used as
  // the provider id suffix (dmenu.<id>) and the usage-tracking key.
  std::string id;
  // Shell string run via /bin/sh -lc; stdout lines become candidates. A tab in a line
  // splits it into title \t description (the raw line is still the selection value).
  std::string command;
  // When set, the activated line is substituted into {selection} and run detached.
  // When unset, the selection is copied to the clipboard.
  std::optional<std::string> exec;
  // Launcher trigger word (e.g. "ssh"), combined with the "/" prefix like
  // the built-in providers (-> "/ssh"). Empty leaves the entry reachable only via
  // global = true, otherwise it is unreachable (surfaced as a config warning).
  std::optional<std::string> prefix;
  std::optional<std::string> label; // Provider overview title; defaults to the id.
  std::optional<std::string> glyph; // Tabler glyph name; defaults to "terminal".
  bool global = false;              // Include results in non-prefixed search.
  bool freeform = false;            // Let typed query text become an activatable result.

  bool operator==(const DmenuEntryConfig&) const = default;
};

struct LauncherProviderConfig {
  std::string name;
  std::string prefix;
  std::optional<bool> global;

  bool operator==(const LauncherProviderConfig&) const = default;
};

// How long the capture bar waits, with the screens moving, before it takes the picture. The values are seconds.
enum class ScreenshotTimer : std::uint8_t {
  Off = 0,
  Seconds3 = 3,
  Seconds5 = 5,
  Seconds10 = 10,
};

constexpr EnumOption<ScreenshotTimer> kScreenshotTimers[] = {
    {ScreenshotTimer::Off, "off", "settings.options.screenshot.timer.off"},
    {ScreenshotTimer::Seconds3, "3", "settings.options.screenshot.timer.3"},
    {ScreenshotTimer::Seconds5, "5", "settings.options.screenshot.timer.5"},
    {ScreenshotTimer::Seconds10, "10", "settings.options.screenshot.timer.10"},
};

// File format for saved screenshots; clipboard copies and pipe commands always receive PNG.
enum class ScreenshotFormat : std::uint8_t {
  Png = 0,
  Jpeg = 1,
  Webp = 2,
  Jxl = 3,
};

constexpr EnumOption<ScreenshotFormat> kScreenshotFormats[] = {
    {ScreenshotFormat::Png, "png", "settings.options.screenshot.format.png"},
    {ScreenshotFormat::Jpeg, "jpeg", "settings.options.screenshot.format.jpeg"},
    {ScreenshotFormat::Webp, "webp", "settings.options.screenshot.format.webp"},
    {ScreenshotFormat::Jxl, "jxl", "settings.options.screenshot.format.jxl"},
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

  // Launcher behavior/appearance. Panel placement for the launcher surface stays
  // under [shell.panel] (launcher_placement/position/open_near_click_launcher),
  // parallel to every other surface.
  enum class LauncherLayout : std::uint8_t {
    Full = 0,
    Simple = 1,
    Start = 2,
  };

  static constexpr EnumOption<LauncherLayout> kLauncherLayouts[] = {
      {LauncherLayout::Full, "full", "settings.options.shell.launcher-layout.full"},
      {LauncherLayout::Simple, "simple", "settings.options.shell.launcher-layout.simple"},
      {LauncherLayout::Start, "start", "settings.options.shell.launcher-layout.start"},
  };

  // How the Start layout shows all apps.
  enum class LauncherStartView : std::uint8_t {
    Category = 0,
    Grid = 1,
    List = 2,
  };

  static constexpr EnumOption<LauncherStartView> kLauncherStartViews[] = {
      {LauncherStartView::Category, "category", "settings.options.shell.launcher-start-view.category"},
      {LauncherStartView::Grid, "grid", "settings.options.shell.launcher-start-view.grid"},
      {LauncherStartView::List, "list", "settings.options.shell.launcher-start-view.list"},
  };

  enum class LauncherDefaultView : std::uint8_t {
    Recent = 0,
    Pinned = 1,
    All = 2,
    Categories = 3,
  };

  static constexpr EnumOption<LauncherDefaultView> kLauncherDefaultViews[] = {
      {LauncherDefaultView::Recent, "recent", "settings.options.shell.launcher-default-view.recent"},
      {LauncherDefaultView::Pinned, "pinned", "settings.options.shell.launcher-default-view.pinned"},
      {LauncherDefaultView::All, "all", "settings.options.shell.launcher-default-view.all"},
      {LauncherDefaultView::Categories, "categories", "settings.options.shell.launcher-default-view.categories"},
  };

  struct LauncherConfig {
    static constexpr std::int32_t kDefaultWidth = 780; // the sheet of the Full look

    LauncherLayout layout = LauncherLayout::Full;
    std::int32_t width = kDefaultWidth;
    // Full layout only: what its list of apps shows first.
    LauncherDefaultView defaultView = LauncherDefaultView::All;
    LauncherStartView startView = LauncherStartView::Category;
    // Simple layout only: show the category chip row under the search field.
    bool categories = true;
    bool categoryIconsOnly = false;
    bool showIcons = true;
    bool appGrid = false;
    bool trackUsage = true;
    bool sortByUsage = true;
    // Desktop entry IDs shown in manual order in the Pinned view.
    std::vector<std::string> pinned;
    // The other results shown before the ones used last: "provider:id" in the user's order.
    std::vector<std::string> favorites;
    // Short names for web addresses: name -> URL, with {query} where a typed value goes; an empty URL turns off a
    // built-in one.
    std::unordered_map<std::string, std::string> quicklinks;
    // What the user calls a result: nickname -> "provider:id"; an empty target is none.
    std::unordered_map<std::string, std::string> nicknames;
    EmojiSkinTone emojiSkinTone = EmojiSkinTone::None;

    struct DmenuConfig {
      std::vector<DmenuEntryConfig> entries;

      bool operator==(const DmenuConfig&) const = default;
    } dmenu;

    std::vector<LauncherProviderConfig> providers;

    bool operator==(const LauncherConfig&) const = default;
  };

  struct MprisConfig {
    std::vector<std::string> blacklist;

    bool operator==(const MprisConfig&) const = default;
  };

  struct ScreenshotConfig {
    bool saveToFile = true;
    bool copyToClipboard = true;
    bool rememberLastRegion = false;
    bool showCursor = false;
    ScreenshotTimer timer = ScreenshotTimer::Off;
    bool annotate = false;
    bool showPreview = true;
    bool pipeToCommand = false;
    // Adds the capture mode (region, window, ...) to saved filenames.
    bool appendModeSuffix = true;
    std::string pipeCommand;
    std::string directory;       // empty = XDG Pictures directory
    std::string filenamePattern; // empty = screenshot_%Y%m%d_%H%M%S
    ScreenshotFormat format = ScreenshotFormat::Png;

    bool operator==(const ScreenshotConfig&) const = default;
  };

  enum class WindowSwitcherStyle : std::uint8_t {
    Carousel = 0,
    Compact = 1,
  };

  static constexpr EnumOption<WindowSwitcherStyle> kWindowSwitcherStyles[] = {
      {WindowSwitcherStyle::Carousel, "carousel", "settings.options.shell.window-switcher-style.carousel"},
      {WindowSwitcherStyle::Compact, "compact", "settings.options.shell.window-switcher-style.compact"},
  };

  struct WindowSwitcherConfig {
    WindowSwitcherStyle style = WindowSwitcherStyle::Carousel;
    bool mru = false;
    bool showAllOutputs = true;
    bool currentWorkspaceOnly = false;

    bool operator==(const WindowSwitcherConfig&) const = default;
  };

  // How the compact Shelf looks: files on glass boards, or one list with tabs.
  enum class ShelfDesign : std::uint8_t {
    Glass = 0,
    Classic = 1,
  };

  static constexpr EnumOption<ShelfDesign> kShelfDesigns[] = {
      {ShelfDesign::Glass, "glass", "settings.options.shell.shelf-design.glass"},
      {ShelfDesign::Classic, "classic", "settings.options.shell.shelf-design.classic"},
  };

  struct ShelfConfig {
    ShelfDesign design = ShelfDesign::Glass;

    bool operator==(const ShelfConfig&) const = default;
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
  int clipboardHistoryMaxEntries = static_cast<int>(noctalia::config::kClipboardHistoryDefaultEntries);
  /// Disables per-app tracking and Control Center usage UI.
  bool screenTimeEnabled = false;
  bool sharedGlContext = true;
  bool disableMipmaps = false;
  ClipboardAutoPasteMode clipboardAutoPaste = ClipboardAutoPasteMode::Auto;
  std::string clipboardImageActionCommand;
  ShadowConfig shadow;
  PanelConfig panel;
  LauncherConfig launcher;
  WindowSwitcherConfig windowSwitcher;
  ShelfConfig shelf;
  MprisConfig mpris;
  ScreenshotConfig screenshot;
  PictureTextConfig pictureText;
  ShellSessionConfig session;
  ShellGreeterSyncConfig greeterSync;

  bool operator==(const ShellConfig&) const = default;
};

struct WeatherConfig {
  bool enabled = true;
  std::string unit = "metric";

  bool operator==(const WeatherConfig&) const = default;
};

struct StorageConfig {
  StorageKeySource keySource = StorageKeySource::SecretService;
  std::string keyFile;

  bool operator==(const StorageConfig&) const = default;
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

struct SystemConfig {
  // The background-service warning (Activity): windowless units over these limits notify once.
  struct BackgroundConfig {
    bool warn = true;
    std::int32_t memoryMb = 200;
    std::int32_t minUptimeMinutes = 30;
    bool operator==(const BackgroundConfig&) const = default;
  };
  BackgroundConfig background;

  bool operator==(const SystemConfig&) const = default;
};

struct AudioConfig {
  bool enableOverdrive = false;
  bool enableSounds = true;
  bool enableVolumeSounds = true;
  bool enableNotificationSounds = true;
  bool enableScreenshotSounds = true;
  float soundVolume = 0.5F;
  bool autoSwitchHdmi = true;

  bool operator==(const AudioConfig&) const = default;
};

// Normalized volume ceiling: overdrive raises it to 150%.
[[nodiscard]] inline float maxAudioVolume(const AudioConfig& audio) noexcept {
  return audio.enableOverdrive ? 1.5F : 1.0F;
}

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

struct BatteryDeviceWarningThreshold {
  std::string selector;
  // 0 disables the low-battery warning notification and widget warning state for this device.
  std::int32_t warningThreshold = 10;

  bool operator==(const BatteryDeviceWarningThreshold&) const = default;
};

struct BatteryConfig {
  // 0 disables the low-battery warning notification and widget warning state by default.
  std::int32_t warningThreshold = 10;
  std::vector<BatteryDeviceWarningThreshold> deviceThresholds;
  // power-profiles-daemon profile applied when the machine switches to AC or battery; empty leaves it alone.
  std::string profileOnAc;
  std::string profileOnBattery;

  bool operator==(const BatteryConfig&) const = default;
};

struct BluetoothConfig {
  // Connect paired, trusted devices when Bluetooth turns on, at startup, and after resume.
  bool connectWhenEnabled = false;
  // Show a notification when a Bluetooth device connects or disconnects.
  bool connectionNotifications = true;

  bool operator==(const BluetoothConfig&) const = default;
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

// Noctalia's own light/dark mode. `follow` tracks [theme].mode, which always drives apps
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

// The theme mode Noctalia's own surfaces run in, still expressed as a ThemeMode so `auto`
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

struct ControlCenterConfig {

  struct CalendarTabConfig {
    bool showEventsCard = true;
    bool showWeekNumbers = false;
    bool nepaliCalendar = false; // month grid in Bikram Sambat; toggled from the month heading
    bool operator==(const CalendarTabConfig&) const = default;
  };

  std::vector<std::string> quickTiles; // quick-sheet tile ids in order (edit mode); empty = every available tile, default order
  CalendarTabConfig calendarTab;
  bool operator==(const ControlCenterConfig&) const = default;
};

// A plugin source: where plugin code comes from. `Git` is a repo URL the host
// caches, updates, and exports plugin runtime files from; `Path` is an
// immutable local directory (e.g. a Nix store path) the host treats read-only
// (update/auto-update/remove are no-ops).
enum class PluginSourceKind : std::uint8_t {
  Git = 0,
  Path = 1,
};

constexpr EnumOption<PluginSourceKind> kPluginSourceKinds[] = {
    {PluginSourceKind::Git, "git", "settings.options.plugins.source.git"},
    {PluginSourceKind::Path, "path", "settings.options.plugins.source.path"},
};

// Background auto-update scope for git plugin sources.
enum class PluginAutoUpdateMode : std::uint8_t {
  None = 0,     // never auto-update
  Official = 1, // only the built-in "official" source
  All = 2,      // every enabled git source
};

constexpr EnumOption<PluginAutoUpdateMode> kPluginAutoUpdateModes[] = {
    {PluginAutoUpdateMode::All, "all", "settings.options.plugins.auto-update.all"},
    {PluginAutoUpdateMode::Official, "official", "settings.options.plugins.auto-update.official"},
    {PluginAutoUpdateMode::None, "none", "settings.options.plugins.auto-update.none"},
};

struct PluginSourceConfig {
  PluginSourceKind kind = PluginSourceKind::Git;
  std::string name;     // stable handle (also the clone subdir for git sources)
  std::string location; // git URL or local path
  bool enabled = true;  // disabled sources are not scanned; their clone is kept
  bool operator==(const PluginSourceConfig&) const = default;
};

// Distribution config: where plugins come from and which are turned on. User
// intent → config (declarative-friendly); clones live under the state dir.
struct PluginsConfig {
  std::vector<PluginSourceConfig> sources;
  std::vector<std::string> enabled; // active plugin ids ("author/plugin"); opt-in for every source
  PluginAutoUpdateMode autoUpdate = PluginAutoUpdateMode::None; // background auto-update scope (startup + every 6h)
  // Plugin-level setting overrides, keyed by plugin id then setting key. Seeded
  // into every entry runtime of the plugin (widget/shortcut/service). Open-ended
  // (validated against the manifest schema), so compared via configEqual rather
  // than the defaulted operator== (which lacks int/double coercion).
  std::unordered_map<std::string, std::unordered_map<std::string, WidgetSettingValue>> pluginSettings;
  bool operator==(const PluginsConfig&) const = default;
};

// Default sources seeded when [plugins] declares no [[plugins.source]]. Empty: a source runs code on the user's
// machine, so only one that Andromeda controls may ship here.
[[nodiscard]] std::vector<PluginSourceConfig> defaultPluginSources();
[[nodiscard]] bool isDefaultPluginSourceName(std::string_view name);
// Whether the background auto-update mode covers `source` (kind, enabled state, and
// official identity for PluginAutoUpdateMode::Official). The official source matches
// by name AND location, so a user-added source that reuses the name is not the
// official source. Pure, so the auto-update tick and its tests share one decision.
[[nodiscard]] bool sourceInAutoUpdateScope(const PluginSourceConfig& source, PluginAutoUpdateMode mode);
// Source names are stable user-facing handles and git source storage directory names.
// Keep them flat so they can never escape the plugin source cache.
[[nodiscard]] bool isValidPluginSourceName(std::string_view name);

enum class CaptionsSource : std::uint8_t { Computer, Microphone };
enum class CaptionsSize : std::uint8_t { Small, Medium, Large };

constexpr EnumOption<CaptionsSource> kCaptionsSources[] = {
    {CaptionsSource::Computer, "computer", "captions.source.computer"},
    {CaptionsSource::Microphone, "microphone", "captions.source.microphone"},
};

constexpr EnumOption<CaptionsSize> kCaptionsSizes[] = {
    {CaptionsSize::Small, "small", "captions.size.small"},
    {CaptionsSize::Medium, "medium", "captions.size.medium"},
    {CaptionsSize::Large, "large", "captions.size.large"},
};

struct AccessibilityConfig {
  float uiScale = Tokens::interfaceDefaultScale;
  float textScale = 1.05F; // text only; ui_scale scales the whole interface
  bool highContrast = false;
  bool flashScreenOnAlerts = false;
  bool liveCaptions = false;
  CaptionsSource captionsSource = CaptionsSource::Computer;
  CaptionsSize captionsSize = CaptionsSize::Medium;
  // Off keeps the captions panel out of screenshots and shared screens.
  bool captionsInScreenshots = false;
  // Empty languages and voice: the user's language.
  std::string captionsLanguage;
  std::string dictationLanguage;
  std::string readVoice;
  float readRate = 1.0F;
  bool operator==(const AccessibilityConfig&) const = default;
};

struct HotCornersConfig {
  bool enabled = false;
  // Hold time in the corner before the action runs. 0 = trigger immediately on enter.
  std::int32_t delayMs = 0;

  struct Corner {
    std::string action = "none";
    std::string command;
    bool operator==(const Corner&) const = default;
  };

  Corner topLeft;
  Corner topRight;
  Corner bottomLeft;
  Corner bottomRight;

  bool operator==(const HotCornersConfig&) const = default;
};

// What opens the on-screen keyboard by itself: nothing, a finger (or pen) on a text field, or also a click.
enum class OnScreenKeyboardOpen : std::uint8_t { Never, Touch, Click };

constexpr EnumOption<OnScreenKeyboardOpen> kOnScreenKeyboardOpens[] = {
    {OnScreenKeyboardOpen::Never, "never", "settings.schema.on-screen-keyboard.open.never"},
    {OnScreenKeyboardOpen::Touch, "touch", "settings.schema.on-screen-keyboard.open.touch"},
    {OnScreenKeyboardOpen::Click, "click", "settings.schema.on-screen-keyboard.open.click"},
};

// Whether a press on a password field of the lock or login screen opens it: a finger's, with Click a mouse's too.
[[nodiscard]] constexpr bool opensOnPress(OnScreenKeyboardOpen open, bool touch) noexcept {
  switch (open) {
  case OnScreenKeyboardOpen::Never:
    return false;
  case OnScreenKeyboardOpen::Touch:
    return touch;
  case OnScreenKeyboardOpen::Click:
    break;
  }
  return true;
}

// The on-screen keyboard (shell/osk): on the lock and login screens and over apps.
struct OnScreenKeyboardConfig {
  bool enabled = true;
  std::string design = "deck";  // deck | pocket
  std::string look = "backlit"; // backlit | clear
  OnScreenKeyboardOpen open = OnScreenKeyboardOpen::Touch;

  bool operator==(const OnScreenKeyboardConfig&) const = default;
};

struct Config {
  std::vector<BarConfig> bars;
  std::unordered_map<std::string, WidgetConfig> widgets;
  WallpaperConfig wallpaper;
  LockscreenConfig lockscreen;
  LockscreenWidgetsConfig lockscreenWidgets;
  DockConfig dock;
  DesktopWidgetsConfig desktopWidgets;
  DesktopIconsConfig desktopIcons;
  HotCornersConfig hotCorners;
  OnScreenKeyboardConfig onScreenKeyboard;
  StorageConfig storage;
  ShellConfig shell;
  OsdConfig osd;
  NotificationConfig notification;
  WeatherConfig weather;
  CalendarConfig calendar;
  NotesConfig notes;
  SystemConfig system;
  AudioConfig audio;
  BrightnessConfig brightness;
  BatteryConfig battery;
  BluetoothConfig bluetooth;
  NightLightConfig nightlight;
  LocationConfig location;
  IdleConfig idle;
  HooksConfig hooks;
  ThemeConfig theme;
  ControlCenterConfig controlCenter;
  PluginsConfig plugins;
  AccessibilityConfig accessibility;
};
// Which top-level config sections changed across a reload. Default-constructed
// to all-true (conservative: "assume everything changed") so any path that does
// not compute a precise diff still fans the reload out to every subscriber.
struct ConfigChangeSet {
  bool bars = true;
  bool widgets = true;
  bool desktopWidgets = true;
  bool lockscreenWidgets = true;
  bool wallpaper = true;
  bool lockscreen = true;
  bool dock = true;
  bool shell = true;
  bool osd = true;
  bool notification = true;
  bool weather = true;
  bool calendar = true;
  bool notes = true;
  bool system = true;
  bool audio = true;
  bool brightness = true;
  bool battery = true;
  bool bluetooth = true;
  bool nightlight = true;
  bool location = true;
  bool idle = true;
  bool hooks = true;
  bool theme = true;
  bool controlCenter = true;
  bool plugins = true;
  bool hotCorners = true;
  bool onScreenKeyboard = true;
  bool storage = true;
  bool accessibility = true;

  [[nodiscard]] bool any() const noexcept {
    return bars
        || widgets
        || desktopWidgets
        || lockscreenWidgets
        || wallpaper
        || lockscreen
        || dock
        || shell
        || osd
        || notification
        || weather
        || calendar
        || system
        || audio
        || brightness
        || battery
        || bluetooth
        || nightlight
        || location
        || idle
        || hooks
        || theme
        || controlCenter
        || plugins
        || hotCorners
        || onScreenKeyboard
        || storage
        || accessibility;
  }
};

// Per-section diff using the same comparison semantics as configEqual()
// (bars/widgets/desktop widgets get their specialized comparators). Implemented
// in config_overrides.cpp alongside those comparators.
[[nodiscard]] ConfigChangeSet computeConfigChangeSet(const Config& prev, const Config& next);
