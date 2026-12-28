#pragma once

#include "config/color_spec.h"
#include "config/config_limits.h"
#include "config/enum_option.h"
#include "config/feature_values.h"
#include "config/override_value.h"
#include "config/widget_setting_value.h"
#include "core/input/key_chord.h"
#include "core/input/keybind_matcher.h"
#include "ui/shadow_style.h"
#include "ui/style.h"
#include "util/chrome_hiding.h"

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

constexpr EnumOption<shell::ChromeHiding> kChromeHidings[] = {
    {shell::ChromeHiding::Never, "never", "settings.options.chrome-hide.never"},
    {shell::ChromeHiding::WhenCovered, "covered", "settings.options.chrome-hide.covered"},
    {shell::ChromeHiding::Always, "always", "settings.options.chrome-hide.always"},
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

struct ShellConfig {
  using ShadowConfig = ShadowStyle;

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
  // The [shell.<name>] tables whose types belong to a feature.
  andromeda::config::FeatureValues features{"shell"};

  bool operator==(const ShellConfig&) const = default;
};

struct Config {
  ShellConfig shell;
  andromeda::config::FeatureValues features{""}; // the features whose section is at the root
};
// Which top-level config sections changed across a reload. Default-constructed
// to all-true (conservative: "assume everything changed") so any path that does
// not compute a precise diff still fans the reload out to every subscriber.
struct ConfigChangeSet {
  bool shell = true;
  andromeda::config::FeatureChanges features; // the features that own their settings, at the root or in [shell]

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
