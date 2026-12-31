#pragma once

#include "config/config_types.h"
#include "config/enum_option.h"
#include "design_tokens.h"
#include "tokens/dock.h"
#include "util/chrome_hiding.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class ConfigService;
struct WaylandOutput;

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

// [dock]
struct DockSettings {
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
  bool operator==(const DockSettings&) const = default;
};

// The dock settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const DockSettings& dockSettings(const Config& config);
[[nodiscard]] DockSettings resolveDockMonitorOverride(const DockSettings& base, const DockMonitorOverride& override);
// The dock on `output`: the first display table that matches it over `base`, with every size grown by `uiScale`.
[[nodiscard]] DockSettings dockForOutput(const DockSettings& base, const WaylandOutput& output, float uiScale);

// Settings renames and deletes only a display's table that no file of the user holds.
[[nodiscard]] bool isOverrideOnlyDockMonitorOverride(const ConfigService& config, std::string_view tableName);
bool createDockMonitorOverride(ConfigService& config, std::string_view match);
bool renameDockMonitorOverride(ConfigService& config, std::string_view oldTableName, std::string_view newMatch);
bool deleteDockMonitorOverride(ConfigService& config, std::string_view tableName);

// The override stays also when the files say the same, so a later change of the files does not undo it.
void setDockEnabled(ConfigService& config, bool enabled);
