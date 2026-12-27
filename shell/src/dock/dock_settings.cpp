#include "bar/bar_widget_config.h"
#include "dock/dock_settings.h"

#include "config/config_service.h"
#include "core/log.h"
#include "dock/dock_settings_schema.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <cmath>
#include <set>

using namespace andromeda::config::schema;

namespace {

  constexpr Logger kLog("config");
  constexpr std::string_view kMonitorKey = "monitor";

  const Schema<DockMonitorOverride>& dockMonitorOverrideSchema() {
    static const Schema<DockMonitorOverride> s = {
        field(&DockMonitorOverride::match, "match"),
        optionalBoolField(&DockMonitorOverride::enabled, "enabled"),
        optionalEnumField(&DockMonitorOverride::place, "place", kDockPlaces),
        optionalEnumField(&DockMonitorOverride::position, "position", kDockEdges),
        optionalBoolField(&DockMonitorOverride::activeMonitorOnly, "active_monitor_only"),
        optionalIntField(&DockMonitorOverride::iconSize, "icon_size", kDockIconSizeRange),
        optionalBoolField(&DockMonitorOverride::compositorBlur, "compositor_blur"),
        optionalIntField(&DockMonitorOverride::radius, "radius", kDockRadiusRange),
        optionalBoolField(&DockMonitorOverride::showRunning, "show_running"),
        optionalEnumField(&DockMonitorOverride::hide, "hide", kChromeHidings),
        optionalBoolField(&DockMonitorOverride::magnification, "magnification"),
        optionalFloatField(
            &DockMonitorOverride::magnificationScale, "magnification_scale", kDockMagnificationScaleRange
        ),
        optionalBoolField(&DockMonitorOverride::showDots, "show_dots"),
        optionalBoolField(&DockMonitorOverride::runningBar, "running_bar"),
        optionalBoolField(&DockMonitorOverride::showTrash, "show_trash"),
        optionalBoolField(&DockMonitorOverride::showStacks, "show_stacks"),
        optionalEnumField(&DockMonitorOverride::launcherPosition, "launcher_position", kDockLauncherPositions),
        field(&DockMonitorOverride::launcherIcon, "launcher_icon"),
        optionalStringVectorField(&DockMonitorOverride::pinned, "pinned"),
    };
    return s;
  }

  // The Windows taskbar takes the dock's place, so it starts with the dock's apps until it has a list of its own, an
  // empty one included.
  void seedTaskbarPins(Config& config) {
    auto& widgets = config.features.get<BarWidgets>().byName;
    const auto taskbar = widgets.find("windows_taskbar");
    if (taskbar != widgets.end() && !taskbar->second.hasSetting("pinned")) {
      taskbar->second.settings["pinned"] = dockSettings(config).pinned;
    }
  }

  bool namesDisplay(const DockMonitorOverride& override, std::string_view match) {
    return override.tableName == match || override.match == match;
  }

  std::vector<std::string> monitorTablePath(std::string_view tableName) {
    return {"dock", std::string(kMonitorKey), std::string(tableName)};
  }

  void monitorTablesInFiles(const toml::table& root, std::set<std::vector<std::string>>& paths) {
    const auto* tables = root["dock"][kMonitorKey].as_table();
    if (tables == nullptr) {
      return;
    }
    for (const auto& [name, node] : *tables) {
      if (node.is_table()) {
        paths.insert(monitorTablePath(name.str()));
      }
    }
  }

  andromeda::config::ListedTable listedDockTable(const Config& /*config*/, const std::vector<std::string>& path) {
    const bool monitor = path.size() == 3 && path[0] == "dock" && path[1] == kMonitorKey;
    return monitor ? andromeda::config::ListedTable::Yes : andromeda::config::ListedTable::No;
  }

} // namespace

const Schema<DockSettings>& dockSettingsSchema() {
  static const Schema<DockSettings> s = {
      field(
          &DockSettings::enabled, "enabled",
          RowSpec{.section = "dock", .group = "general", .tags = "launcher apps"}
      ),
      enumField(&DockSettings::place, "place", kDockPlaces),
      enumField(
          &DockSettings::position, "position", kDockEdges,
          RowSpec{
              .kind = RowSpec::Kind::Select,
              .section = "dock",
              .group = "layout",
              .title = "shared.position",
              .tags = "edge",
              .segmented = true,
          }
      ),
      field(
          &DockSettings::activeMonitorOnly, "active_monitor_only",
          RowSpec{.section = "dock", .group = "position-spacing", .tags = "monitor"}
      ),
      field(
          &DockSettings::compositorBlur, "compositor_blur",
          RowSpec{.section = "dock", .group = "effects", .tags = "blur background effect"}
      ),
      field(
          &DockSettings::showRunning, "show_running", RowSpec{.section = "dock", .group = "behavior", .tags = "windows"}
      ),
      enumField(
          &DockSettings::hide, "hide", kChromeHidings,
          RowSpec{
              .kind = RowSpec::Kind::Select,
              .section = "dock",
              .group = "behavior",
              .title = "shared.hide",
              .tags = "autohide auto hide covered overlap window",
              .segmented = true,
          }
      ),
      field(
          &DockSettings::magnification, "magnification",
          RowSpec{.section = "dock", .group = "focus-styling", .tags = "magnify zoom mac"}
      ),
      field(
          &DockSettings::magnificationScale, "magnification_scale", kDockMagnificationScaleRange,
          RowSpec{.kind = RowSpec::Kind::Slider, .section = "dock", .group = "focus-styling", .tags = "magnify zoom"}
      ),
      field(&DockSettings::showDots, "show_dots"),
      field(&DockSettings::runningBar, "running_bar"),
      field(
          &DockSettings::showTrash, "show_trash", RowSpec{.section = "dock", .group = "behavior", .tags = "trash bin"}
      ),
      field(
          &DockSettings::showStacks, "show_stacks",
          RowSpec{.section = "dock", .group = "behavior", .tags = "downloads shelf stacks"}
      ),
      enumField(
          &DockSettings::launcherPosition, "launcher_position", kDockLauncherPositions,
          RowSpec{
              .kind = RowSpec::Kind::Select,
              .section = "dock",
              .group = "layout",
              .tags = "launcher apps grid",
              .segmented = true,
          }
      ),
      field(
          &DockSettings::launcherIcon, "launcher_icon",
          RowSpec{
              .kind = RowSpec::Kind::Text,
              .section = "dock",
              .group = "dock-launcher",
              .tags = "launcher apps icon glyph",
              .placeholder = "grain",
          }
      ),
      field(&DockSettings::pinned, "pinned"),
      namedMap<DockSettings, DockMonitorOverride>(
          &DockSettings::monitorOverrides, kMonitorKey, dockMonitorOverrideSchema(),
          [](DockMonitorOverride& out, std::string_view name) {
            out.tableName = name;
            out.match = name;
          },
          [](const DockMonitorOverride& in) { return in.tableName; }
      ),
  };
  return s;
}

const andromeda::config::FeatureSettings& dockFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = [] {
    andromeda::config::FeatureSettings declared =
        andromeda::config::declareSettings<DockSettings>("", "dock", "idle", dockSettingsSchema());
    declared.overrides = {.tablesInFiles = monitorTablesInFiles, .listedTable = listedDockTable};
    declared.amendConfig = seedTaskbarPins;
    return declared;
  }();
  return feature;
}

const DockSettings& dockSettings(const Config& config) { return config.features.get<DockSettings>(); }

DockSettings resolveDockMonitorOverride(const DockSettings& base, const DockMonitorOverride& override) {
  DockSettings resolved = base;
  resolved.monitorOverrides.clear();

  if (override.enabled)
    resolved.enabled = *override.enabled;
  if (override.place)
    resolved.place = *override.place;
  if (override.position)
    resolved.position = *override.position;
  if (override.activeMonitorOnly)
    resolved.activeMonitorOnly = *override.activeMonitorOnly;
  if (override.iconSize)
    resolved.iconSize = *override.iconSize;
  if (override.compositorBlur)
    resolved.compositorBlur = *override.compositorBlur;
  if (override.radius)
    resolved.radius = *override.radius;
  if (override.showRunning)
    resolved.showRunning = *override.showRunning;
  if (override.hide)
    resolved.hide = *override.hide;
  if (override.magnification)
    resolved.magnification = *override.magnification;
  if (override.magnificationScale)
    resolved.magnificationScale = *override.magnificationScale;
  if (override.showDots)
    resolved.showDots = *override.showDots;
  if (override.runningBar)
    resolved.runningBar = *override.runningBar;
  if (override.showTrash)
    resolved.showTrash = *override.showTrash;
  if (override.showStacks)
    resolved.showStacks = *override.showStacks;
  if (override.launcherPosition)
    resolved.launcherPosition = *override.launcherPosition;
  if (override.launcherIcon)
    resolved.launcherIcon = *override.launcherIcon;
  if (override.pinned)
    resolved.pinned = *override.pinned;

  return resolved;
}

DockSettings dockForOutput(const DockSettings& base, const WaylandOutput& output, float uiScale) {
  DockSettings resolved = base;
  for (const auto& ovr : base.monitorOverrides) {
    if (!outputMatchesSelector(ovr.match, output)) {
      continue;
    }

    kLog.debug(
        "dock monitor override \"{}\" matched output {} ({})", ovr.match, output.connectorName, output.description
    );

    resolved = resolveDockMonitorOverride(base, ovr);
    break;
  }
  resolved.monitorOverrides.clear();

  const float scale = std::max(0.1F, uiScale);
  const auto px = [scale](std::int32_t v) { return static_cast<std::int32_t>(std::lround(static_cast<float>(v) * scale)); };
  resolved.iconSize = px(resolved.iconSize);
  resolved.radius = px(resolved.radius);
  resolved.scale = scale;
  return resolved;
}

bool isOverrideOnlyDockMonitorOverride(const ConfigService& config, std::string_view tableName) {
  return !tableName.empty() && config.isOverrideOnlyTable(monitorTablePath(tableName));
}

bool createDockMonitorOverride(ConfigService& config, std::string_view match) {
  if (config.deferWhileOverridesUnsettled([&config, match = std::string(match)] {
        createDockMonitorOverride(config, match);
      })) {
    return true;
  }
  if (match.empty()
      || std::ranges::any_of(dockSettings(config.config()).monitorOverrides, [match](const DockMonitorOverride& o) {
           return namesDisplay(o, match);
         })) {
    return false;
  }
  return config.createOverrideTable(monitorTablePath(match));
}

bool renameDockMonitorOverride(ConfigService& config, std::string_view oldTableName, std::string_view newMatch) {
  if (config.deferWhileOverridesUnsettled(
          [&config, oldTableName = std::string(oldTableName), newMatch = std::string(newMatch)] {
            renameDockMonitorOverride(config, oldTableName, newMatch);
          }
      )) {
    return true;
  }
  if (newMatch.empty() || oldTableName == newMatch || !isOverrideOnlyDockMonitorOverride(config, oldTableName)) {
    return false;
  }
  if (std::ranges::any_of(
          dockSettings(config.config()).monitorOverrides, [oldTableName, newMatch](const DockMonitorOverride& o) {
            return o.tableName != oldTableName && namesDisplay(o, newMatch);
          }
      )) {
    return false;
  }
  return config.renameOverrideTable(monitorTablePath(oldTableName), monitorTablePath(newMatch));
}

bool deleteDockMonitorOverride(ConfigService& config, std::string_view tableName) {
  if (config.deferWhileOverridesUnsettled([&config, tableName = std::string(tableName)] {
        deleteDockMonitorOverride(config, tableName);
      })) {
    return true;
  }
  if (!isOverrideOnlyDockMonitorOverride(config, tableName)) {
    return false;
  }
  return config.clearOverride(monitorTablePath(tableName));
}

void setDockEnabled(ConfigService& config, bool enabled) {
  if (config.deferWhileOverridesUnsettled([&config, enabled] { setDockEnabled(config, enabled); })) {
    return;
  }
  config.setStandingOverride({"dock", "enabled"}, enabled, dockSettings(config.config()).enabled == enabled);
}
