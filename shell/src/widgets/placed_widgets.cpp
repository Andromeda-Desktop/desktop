#include "widgets/placed_widgets.h"

#include "config/config_validate.h"
#include "config/schema/engine.h"
#include "config/widget_config.h"
#include "core/log.h"
#include "scripting/plugin_manager.h"
#include "scripting/plugin_registry.h"
#include "time/time_format.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <unordered_set>
#include <utility>

namespace widgets {
  namespace schema = andromeda::config::schema;

  namespace {

    constexpr Logger kLog("config");

    DesktopWidgetState readPlacedWidget(std::string_view id, const toml::table& widgetTable, const PlacedKind& kind) {
      DesktopWidgetState widget;
      widget.id = std::string(id);
      if (auto explicitId = widgetTable["id"].value<std::string>()) {
        widget.id = *explicitId;
      }
      if (auto type = widgetTable["type"].value<std::string>()) {
        widget.type = *type;
      }
      if (auto output = widgetTable["output"].value<std::string>()) {
        widget.outputName = *output;
      }
      if (auto cx = schema::finiteDouble(widgetTable["cx"])) {
        widget.cx = static_cast<float>(*cx);
      }
      if (auto cy = schema::finiteDouble(widgetTable["cy"])) {
        widget.cy = static_cast<float>(*cy);
      }
      if (auto placementWidth = schema::finiteDouble(widgetTable["placement_width"])) {
        widget.placementWidth = std::max(0.0F, static_cast<float>(*placementWidth));
      }
      if (auto placementHeight = schema::finiteDouble(widgetTable["placement_height"])) {
        widget.placementHeight = std::max(0.0F, static_cast<float>(*placementHeight));
      }
      if (auto boxWidth = schema::finiteDouble(widgetTable["box_width"])) {
        widget.boxWidth = std::max(0.0F, static_cast<float>(*boxWidth));
      }
      if (auto boxHeight = schema::finiteDouble(widgetTable["box_height"])) {
        widget.boxHeight = std::max(0.0F, static_cast<float>(*boxHeight));
      }
      if (auto rotation = schema::finiteDouble(widgetTable["rotation"])) {
        widget.rotationRad = static_cast<float>(*rotation);
      }
      if (auto flipX = widgetTable["flip_x"].value<bool>()) {
        widget.flipX = *flipX;
      }
      if (auto flipY = widgetTable["flip_y"].value<bool>()) {
        widget.flipY = *flipY;
      }
      if (auto enabled = widgetTable["enabled"].value<bool>()) {
        widget.enabled = *enabled;
      }
      if (const auto* settingsTable = widgetTable["settings"].as_table()) {
        for (const auto& [key, value] : *settingsTable) {
          if (auto parsed = andromeda::config::readWidgetSettingValue(value); parsed.has_value()) {
            widget.settings.emplace(std::string(key.str()), std::move(*parsed));
          }
        }
      }
      settings::checkColorSettings(
          kind.schemaOf(widget.type, nullptr), widget.settings,
          std::string(kind.section) + ".widget." + widget.id + ".settings."
      );
      return widget;
    }

    // Wrong-type checks for the keys readPlacedWidgets reads by hand; it skips bad values silently.
    void validateSectionTypes(const toml::table& section, std::string_view prefix, schema::Diagnostics& diag) {
      struct Expected {
        std::string_view key;
        bool (*matches)(const toml::node&);
        std::string_view description;
      };
      constexpr auto isBool = [](const toml::node& n) { return n.is_boolean(); };
      constexpr auto isInt = [](const toml::node& n) { return n.value<std::int64_t>().has_value(); };
      constexpr auto isNumber = [](const toml::node& n) { return n.is_number(); };
      constexpr auto isString = [](const toml::node& n) { return n.is_string(); };
      constexpr auto isTable = [](const toml::node& n) { return n.is_table(); };
      const auto check = [&diag](const toml::table& tbl, std::string_view base, std::span<const Expected> keys) {
        for (const Expected& expected : keys) {
          if (const toml::node* node = tbl.get(expected.key); node != nullptr && !expected.matches(*node)) {
            schema::warnWrongType(diag, schema::joinPath(base, expected.key), *node, expected.description);
          }
        }
      };

      static constexpr std::array kSection = {
          Expected{"enabled", isBool, "a boolean"},
          Expected{"schema_version", isInt, "an integer"},
          Expected{"grid", isTable, "a table"},
          Expected{"widget", isTable, "a table"},
      };
      check(section, prefix, kSection);
      if (const toml::node* order = section.get("widget_order"); order != nullptr) {
        if (const auto* arr = order->as_array()) {
          (void)schema::readStringArray(*arr, schema::joinPath(prefix, "widget_order"), diag);
        } else {
          schema::warnWrongType(diag, schema::joinPath(prefix, "widget_order"), *order, "an array of strings");
        }
      }
      if (const auto* grid = section["grid"].as_table()) {
        static constexpr std::array kGrid = {
            Expected{"visible", isBool, "a boolean"},
            Expected{"cell_size", isInt, "an integer"},
            Expected{"major_interval", isInt, "an integer"},
        };
        check(*grid, schema::joinPath(prefix, "grid"), kGrid);
      }
      const auto* widgets = section["widget"].as_table();
      if (widgets == nullptr) {
        return;
      }
      static constexpr std::array kWidget = {
          Expected{"id", isString, "a string"},
          Expected{"type", isString, "a string"},
          Expected{"output", isString, "a string"},
          Expected{"cx", isNumber, "a number"},
          Expected{"cy", isNumber, "a number"},
          Expected{"placement_width", isNumber, "a number"},
          Expected{"placement_height", isNumber, "a number"},
          Expected{"box_width", isNumber, "a number"},
          Expected{"box_height", isNumber, "a number"},
          Expected{"rotation", isNumber, "a number"},
          Expected{"flip_x", isBool, "a boolean"},
          Expected{"flip_y", isBool, "a boolean"},
          Expected{"enabled", isBool, "a boolean"},
          Expected{"settings", isTable, "a table"},
      };
      const std::string widgetBase = schema::joinPath(prefix, "widget");
      for (const auto& [id, node] : *widgets) {
        if (const auto* tbl = node.as_table()) {
          check(*tbl, schema::joinPath(widgetBase, id.str()), kWidget);
        } else {
          schema::warnWrongType(diag, schema::joinPath(widgetBase, id.str()), node, "a table");
        }
      }
    }

  } // namespace

  void readPlacedWidgets(
      const toml::table& section, const PlacedKind& kind, bool& enabled, std::int32_t& schemaVersion,
      DesktopWidgetsGridState& grid, std::vector<DesktopWidgetState>& widgets
  ) {
    if (auto v = section["enabled"].value<bool>()) {
      enabled = *v;
    }
    if (auto v = section["schema_version"].value<std::int64_t>()) {
      schemaVersion = static_cast<std::int32_t>(*v);
    }
    if (const auto* gridTable = section["grid"].as_table()) {
      if (auto visible = (*gridTable)["visible"].value<bool>()) {
        grid.visible = *visible;
      }
      if (auto cellSize = (*gridTable)["cell_size"].value<std::int64_t>()) {
        grid.cellSize = std::clamp(static_cast<std::int32_t>(*cellSize), 8, 256);
      }
      if (auto majorInterval = (*gridTable)["major_interval"].value<std::int64_t>()) {
        grid.majorInterval = std::clamp(static_cast<std::int32_t>(*majorInterval), 1, 16);
      }
    }
    const auto* widgetsTable = section["widget"].as_table();
    if (widgetsTable == nullptr) {
      return;
    }
    std::vector<DesktopWidgetState> parsedWidgets;
    parsedWidgets.reserve(widgetsTable->size());
    for (const auto& [idNode, widgetNode] : *widgetsTable) {
      const auto* widgetTable = widgetNode.as_table();
      if (widgetTable == nullptr) {
        continue;
      }
      DesktopWidgetState widget;
      try {
        widget = readPlacedWidget(idNode.str(), *widgetTable, kind);
      } catch (const std::exception& e) {
        kLog.warn("{}.widget.{}: {}", kind.section, idNode.str(), e.what());
        continue;
      }
      if (!widget.id.empty() && !widget.type.empty()) {
        parsedWidgets.push_back(std::move(widget));
      }
    }

    std::vector<std::string> order;
    bool orderSpecified = false;
    if (const auto* orderNode = section.get("widget_order")) {
      if (const auto* arr = orderNode->as_array()) {
        schema::Diagnostics sink; // validatePlacedWidgets reports them
        order = schema::readStringArray(*arr, "widget_order", sink);
      }
      orderSpecified = true;
    }

    widgets.clear();
    std::vector<bool> used(parsedWidgets.size(), false);
    for (const auto& orderedId : order) {
      for (std::size_t i = 0; i < parsedWidgets.size(); ++i) {
        if (!used[i] && parsedWidgets[i].id == orderedId) {
          used[i] = true;
          widgets.push_back(std::move(parsedWidgets[i]));
          break;
        }
      }
    }
    if (!orderSpecified) {
      for (std::size_t i = 0; i < parsedWidgets.size(); ++i) {
        if (!used[i]) {
          widgets.push_back(std::move(parsedWidgets[i]));
        }
      }
    }
  }

  void validatePlacedWidgets(
      const toml::table& root, const PlacedKind& kind, schema::Diagnostics& diag,
      andromeda::config::ValidationScope& scope
  ) {
    const auto* section = root[kind.section].as_table();
    if (section == nullptr) {
      return;
    }
    const std::string prefix(kind.section);
    validateSectionTypes(*section, prefix, diag);
    static const std::unordered_set<std::string> kTopLevel = {
        "enabled", "schema_version", "grid", "widget", "widget_order"
    };
    for (const auto& [key, node] : *section) {
      (void)node;
      if (!kTopLevel.contains(std::string(key.str()))) {
        diag.warn(prefix + "." + std::string(key.str()), "unknown setting");
      }
    }
    if (const auto* grid = (*section)["grid"].as_table()) {
      static const std::unordered_set<std::string> kGrid = {
          "visible",
          "cell_size",
          "major_interval",
      };
      for (const auto& [key, node] : *grid) {
        (void)node;
        if (!kGrid.contains(std::string(key.str()))) {
          diag.warn(prefix + ".grid." + std::string(key.str()), "unknown setting");
        }
      }
    }
    const auto* widgets = (*section)["widget"].as_table();
    if (widgets == nullptr) {
      return;
    }
    static const std::unordered_set<std::string> kWidgetKeys = {
        "id",        "type",       "output",   "cx",     "cy",     "placement_width", "placement_height",
        "box_width", "box_height", "rotation", "flip_x", "flip_y", "enabled",         "settings",
    };
    for (const auto& [id, node] : *widgets) {
      const auto* tbl = node.as_table();
      if (tbl == nullptr) {
        continue;
      }
      const std::string idStr(id.str());
      const std::string base = prefix + ".widget." + idStr;
      for (const auto& [key, value] : *tbl) {
        (void)value;
        if (!kWidgetKeys.contains(std::string(key.str()))) {
          diag.warn(base + "." + std::string(key.str()), "unknown setting");
        }
      }
      const std::string type = (*tbl)["type"].value<std::string>().value_or("");
      auto& pluginRegistry =
          scope.once<scripting::PluginRegistry>([&root] { return scripting::candidatePluginRegistry(root); });
      const auto pluginEntry = pluginRegistry.resolve(type);
      const bool isPluginWidget =
          pluginEntry.has_value() && pluginEntry->entry->kind == scripting::PluginEntryKind::DesktopWidget;
      if (!kind.isBuiltInType(type) && !isPluginWidget) {
        diag.warn(base, "unrecognized " + std::string(kind.name) + " widget type \"" + type + "\"");
        continue;
      }
      const auto* settingsTbl = (*tbl)["settings"].as_table();
      if (settingsTbl == nullptr) {
        continue;
      }
      andromeda::config::validateSettingsMap(
          *settingsTbl, kind.schemaOf(type, &pluginRegistry), base + ".settings",
          /*flagUnknown=*/true, diag, {}, base
      );
      if (type == "clock") {
        if (const auto timezone = (*settingsTbl)["timezone"].value<std::string>();
            timezone.has_value() && !isValidTimezone(*timezone)) {
          diag.componentError(
              base + ".settings.timezone", base, "unknown timezone \"" + *timezone + "\"", "clock.timezone.unknown"
          );
        }
      }
    }
  }

  bool restorePlacedWidget(
      std::vector<DesktopWidgetState>& candidate, const std::vector<DesktopWidgetState>& active,
      const PlacedKind& kind, std::string_view ownerPath
  ) {
    const auto id = andromeda::config::componentOwnerId(ownerPath, std::string(kind.section) + ".widget.");
    if (!id.has_value()) {
      return false;
    }
    const auto candidateWidget = std::ranges::find(candidate, *id, &DesktopWidgetState::id);
    const auto activeWidget = std::ranges::find(active, *id, &DesktopWidgetState::id);
    if (activeWidget != active.end()) {
      if (candidateWidget != candidate.end()) {
        *candidateWidget = *activeWidget;
      } else {
        candidate.push_back(*activeWidget);
      }
    } else if (candidateWidget != candidate.end()) {
      candidate.erase(candidateWidget);
    }
    return true;
  }

} // namespace widgets
