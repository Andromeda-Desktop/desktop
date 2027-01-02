#include "widgets/placed_widgets.h"

#include "config/config_service.h"
#include "config/config_validate.h"
#include "config/override_draft.h"
#include "config/schema/engine.h"
#include "config/widget_config.h"
#include "core/log.h"
#include "scripting/plugin_manager.h"
#include "scripting/plugin_registry.h"
#include "time/time_format.h"
#include "widgets/desktop_widget_form.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <functional>
#include <span>
#include <unordered_set>
#include <utility>

namespace widgets {
  namespace schema = andromeda::config::schema;

  namespace {

    constexpr Logger kLog("config");

    GridWidgetState readPlacedWidget(std::string_view id, const toml::table& widgetTable, const PlacedKind& kind) {
      GridWidgetState widget;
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
      const std::string context = std::string(kind.section) + ".widget." + widget.id;
      settings::checkColorSettings(kind.schemaOf(widget.type, nullptr), widget.settings, context + ".settings.");
      widget.spot = readDesktopSpot(widgetTable, context);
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

    const std::unordered_set<std::string>& placedWidgetKeys() {
      static const std::unordered_set<std::string> keys = {
          "id",        "type",       "output",   "cx",     "cy",     "placement_width", "placement_height",
          "box_width", "box_height", "rotation", "flip_x", "flip_y", "enabled",         "settings",
      };
      return keys;
    }

    bool isWidgetKey(std::string_view key) {
      return placedWidgetKeys().contains(std::string(key))
          || std::ranges::contains(kFreeSpotKeys, key)
          || std::ranges::contains(kGridSpotKeys, key);
    }

    // The parser reads a wrong place as the middle, a wrong grid number as 0 and a wrong size name as small.
    void validateSpot(const toml::table& widget, const std::string& base, schema::Diagnostics& diag) {
      for (const std::string_view key : kFreeSpotKeys) {
        if (const toml::node* node = widget.get(key); node != nullptr && !node->is_number()) {
          schema::warnWrongType(diag, schema::joinPath(base, key), *node, "a number");
        }
      }
      for (const std::string_view key : kGridSpotKeys) {
        const toml::node* node = widget.get(key);
        if (node == nullptr) {
          continue;
        }
        if (key == "size") {
          const auto name = node->value<std::string_view>();
          if (!name || !widgetSizeFromName(*name)) {
            diag.warn(schema::joinPath(base, key), "unknown widget size");
          }
        } else if (!node->is_integer()) {
          schema::warnWrongType(diag, schema::joinPath(base, key), *node, "an integer");
        }
      }
    }

    // Compares numbers by value: 1 and 1.0 are the same setting.
    bool samePlacedWidget(const GridWidgetState& a, const GridWidgetState& b) {
      return a.id == b.id
          && a.type == b.type
          && a.outputName == b.outputName
          && a.spot == b.spot
          && a.enabled == b.enabled
          && andromeda::config::storedSettingsEqual(a.settings, b.settings);
    }

    // `full`: with the keys that a widget at its defaults may leave out.
    toml::table placedWidgetTable(const GridWidgetState& widget, bool full) {
      toml::table table;
      table.insert_or_assign("type", widget.type);
      table.insert_or_assign("output", widget.outputName);
      writeDesktopSpot(table, widget.spot);
      if (full || !widget.enabled) {
        table.insert_or_assign("enabled", widget.enabled);
      }
      if (full || !widget.settings.empty()) {
        toml::table settings;
        for (const auto& [key, value] : widget.settings) {
          andromeda::config::insertWidgetSettingValue(settings, key, value);
        }
        table.insert_or_assign("settings", std::move(settings));
      }
      return table;
    }

    toml::table gridTable(const DesktopWidgetsGridState& grid) {
      toml::table table;
      table.insert_or_assign("visible", grid.visible);
      table.insert_or_assign("cell_size", static_cast<std::int64_t>(grid.cellSize));
      table.insert_or_assign("major_interval", static_cast<std::int64_t>(grid.majorInterval));
      return table;
    }

    // What a newer version wrote about a widget: keys this one does not know, and settings of a form it cannot read.
    void keepNewerKeys(toml::table& table, const toml::table& held) {
      for (const auto& [key, value] : held) {
        if (!isWidgetKey(key.str())) {
          table.insert(key, value);
        }
      }
      if (const auto* settings = held["settings"].as_table()) {
        for (const auto& [key, value] : *settings) {
          if (!andromeda::config::readWidgetSettingValue(value).has_value()) {
            table.insert("settings", toml::table{}).first->second.as_table()->insert(key, value);
          }
        }
      }
    }

    void writePlacement(
        toml::table& section, const DesktopWidgetsGridState& grid, const std::vector<GridWidgetState>& widgets
    ) {
      toml::table gridNext = gridTable(grid);
      if (const auto* held = section["grid"].as_table()) {
        for (const auto& [key, value] : *held) {
          gridNext.insert(key, value);
        }
      }
      toml::table widgetTable;
      toml::array order;
      const auto* heldWidgets = section["widget"].as_table();
      for (const auto& widget : widgets) {
        if (widget.id.empty() || widget.type.empty()) {
          continue;
        }
        toml::table next = placedWidgetTable(widget, false);
        if (const auto* held = heldWidgets != nullptr ? (*heldWidgets)[widget.id].as_table() : nullptr) {
          keepNewerKeys(next, *held);
        }
        widgetTable.insert_or_assign(widget.id, std::move(next));
        order.push_back(widget.id);
      }
      section.insert_or_assign("grid", std::move(gridNext));
      section.insert_or_assign("widget", std::move(widgetTable));
      section.insert_or_assign("widget_order", std::move(order));
    }

    // Erases the keys of `section` that say what `base` already says; an empty list says what a missing one does.
    void dropSameAsBase(toml::table& section, const toml::table* base) {
      const auto only = [](const toml::table* table, const std::string& key) {
        toml::table out;
        const toml::node* node = table != nullptr ? table->get(key) : nullptr;
        if (node != nullptr) {
          node->visit([&](const auto& value) {
            if constexpr (requires {
                            value.empty();
                            value.begin();
                          }) {
              if (value.empty()) {
                return;
              }
            }
            out.insert(key, value);
          });
        }
        return out;
      };
      std::vector<std::string> keys;
      for (const auto& [key, node] : section) {
        keys.emplace_back(key.str());
      }
      for (const std::string& key : keys) {
        if (only(&section, key) == only(base, key)) {
          section.erase(key);
        }
      }
    }

  } // namespace

  void detail::readPlacedWidgets(
      const toml::table& section, const PlacedKind& kind, bool& enabled, std::int32_t& schemaVersion,
      DesktopWidgetsGridState& grid, std::vector<GridWidgetState>& widgets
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
    std::vector<GridWidgetState> parsedWidgets;
    parsedWidgets.reserve(widgetsTable->size());
    for (const auto& [idNode, widgetNode] : *widgetsTable) {
      const auto* widgetTable = widgetNode.as_table();
      if (widgetTable == nullptr) {
        continue;
      }
      GridWidgetState widget;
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
    if ((*section)["schema_version"].value_or(std::int64_t{0}) > kDesktopWidgetsSchemaVersion) {
      diag.warn(prefix + ".schema_version", "made by a newer version: the widget layout is read-only");
    }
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
    for (const auto& [id, node] : *widgets) {
      const auto* tbl = node.as_table();
      if (tbl == nullptr) {
        continue;
      }
      const std::string idStr(id.str());
      const std::string base = prefix + ".widget." + idStr;
      for (const auto& [key, value] : *tbl) {
        (void)value;
        if (!isWidgetKey(key.str())) {
          diag.warn(base + "." + std::string(key.str()), "unknown setting");
        }
      }
      validateSpot(*tbl, base, diag);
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
      std::vector<GridWidgetState>& candidate, const std::vector<GridWidgetState>& active, const PlacedKind& kind,
      std::string_view ownerPath
  ) {
    const auto id = andromeda::config::componentOwnerId(ownerPath, std::string(kind.section) + ".widget.");
    if (!id.has_value()) {
      return false;
    }
    const auto candidateWidget = std::ranges::find(candidate, *id, &GridWidgetState::id);
    const auto activeWidget = std::ranges::find(active, *id, &GridWidgetState::id);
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

  bool detail::samePlacedWidgets(const std::vector<GridWidgetState>& a, const std::vector<GridWidgetState>& b) {
    return std::ranges::equal(a, b, samePlacedWidget);
  }

  toml::table detail::writePlacedSection(
      bool enabled, std::int32_t schemaVersion, const DesktopWidgetsGridState& grid,
      const std::vector<GridWidgetState>& widgets
  ) {
    toml::table table;
    table.insert_or_assign("enabled", enabled);
    table.insert_or_assign("schema_version", static_cast<std::int64_t>(schemaVersion));
    table.insert_or_assign("grid", gridTable(grid));
    if (!widgets.empty()) {
      toml::array order;
      toml::table widgetTable;
      for (const auto& widget : widgets) {
        if (widget.id.empty()) {
          continue;
        }
        order.push_back(widget.id);
        widgetTable.insert_or_assign(widget.id, placedWidgetTable(widget, true));
      }
      table.insert_or_assign("widget_order", std::move(order));
      table.insert_or_assign("widget", std::move(widgetTable));
    }
    return table;
  }

  bool detail::knowsPlacedPath(const std::vector<std::string>& path, const PlacedKind& kind) {
    if (!kind.knowsWidgetPaths) {
      return false;
    }
    if (path.size() == 2 && path[1] == "widget_order") {
      return true;
    }
    if (path.size() < 2 || path[1] != "widget") {
      return false;
    }
    if (path.size() <= 3) {
      return true;
    }
    if (!isWidgetKey(path[3])) {
      return false;
    }
    return path.size() == 4 || path[3] == "settings";
  }

  void detail::listPlacedPaths(const PlacedKind& kind, std::vector<std::string>& paths) {
    const std::string widget = schema::joinPath(kind.section, "widget.<id>");
    paths.push_back(schema::joinPath(kind.section, "widget_order"));
    for (const std::string& key : placedWidgetKeys()) {
      if (key != "settings") {
        paths.push_back(schema::joinPath(widget, key));
      }
    }
    for (const std::string_view key : kFreeSpotKeys) {
      paths.push_back(schema::joinPath(widget, key));
    }
    for (const std::string_view key : kGridSpotKeys) {
      paths.push_back(schema::joinPath(widget, key));
    }
  }

  namespace {
    const schema::Schema<DesktopWidgetsGridState>& desktopWidgetsGridSchema() {
      static const schema::Schema<DesktopWidgetsGridState> s = {
          schema::field(&DesktopWidgetsGridState::visible, "visible"),
          schema::field(&DesktopWidgetsGridState::cellSize, "cell_size", schema::Range<std::int64_t>{8, 256}),
          schema::field(&DesktopWidgetsGridState::majorInterval, "major_interval", schema::Range<std::int64_t>{1, 16}),
      };
      return s;
    }
  } // namespace

  const schema::Schema<DesktopWidgetsConfig>& desktopWidgetsSchema() {
    static const schema::Schema<DesktopWidgetsConfig> s = {
        schema::field(
            &DesktopWidgetsConfig::enabled, "enabled",
            schema::RowSpec{.section = "desktop", .group = "widgets", .label = "desktop.widgets", .tags = "desktop"}
        ),
        schema::field(&DesktopWidgetsConfig::schemaVersion, "schema_version"),
        schema::subTable(&DesktopWidgetsConfig::grid, "grid", desktopWidgetsGridSchema()),
    };
    return s;
  }

  const schema::Schema<LockscreenWidgetsConfig>& lockscreenWidgetsSchema() {
    static const schema::Schema<LockscreenWidgetsConfig> s = {
        schema::field(
            &LockscreenWidgetsConfig::enabled, "enabled",
            schema::RowSpec{
                .section = "security",
                .group = "lock-screen",
                .label = "lockscreen.widgets",
                .tags = "lock screen widgets layout",
            }
        ),
        schema::field(&LockscreenWidgetsConfig::schemaVersion, "schema_version"),
        schema::subTable(&LockscreenWidgetsConfig::grid, "grid", desktopWidgetsGridSchema()),
    };
    return s;
  }

  namespace {
    // The version of a layout of an older form: 2 from before the grid, 3 on the grid. Nullopt: the form is today's.
    std::optional<int> oldLayoutVersion(const toml::table& section) {
      const toml::table* widgets = section["widget"].as_table();
      const auto version = section["schema_version"].value_or(std::int64_t{2});
      if (widgets == nullptr || widgets->empty() || version >= kDesktopWidgetsSchemaVersion) {
        return std::nullopt;
      }
      return version < 3 ? 2 : 3;
    }

    // True while the first write over an older form waits for a copy of it, after which `again` runs.
    bool keepsOldLayout(
        ConfigService& config, OverrideDraft& draft, const char* section, std::string_view name,
        std::function<void()> again
    ) {
      const toml::node* node = draft.find({section});
      const toml::table* held = node != nullptr ? node->as_table() : nullptr;
      const std::optional<int> version = held != nullptr ? oldLayoutVersion(*held) : std::nullopt;
      if (!version
          || !config.copyOverrideSection(section, std::format("{}-v{}.toml", name, *version), std::move(again))) {
        return false;
      }
      draft.postpone();
      return true;
    }
  } // namespace

  bool desktopWidgetsInOverrides(const ConfigService& config) {
    return config.hasOverride({"desktop_widgets", "widget"}) || config.hasOverride({"desktop_widgets", "widget_order"});
  }

  bool setDesktopWidgetsState(ConfigService& config, const DesktopWidgetsConfig& state) {
    return config.editOverrides(
        [&config, state](OverrideDraft& draft) {
          // A layout from a newer release holds forms this one does not know: it is never overwritten.
          if (config.config().features.get<DesktopWidgetsConfig>().schemaVersion > kDesktopWidgetsSchemaVersion) {
            return false;
          }
          if (keepsOldLayout(config, draft, "desktop_widgets", "desktop-widgets", [&config, state] {
                setDesktopWidgetsState(config, state);
              })) {
            return true;
          }
          const toml::node* node = draft.find({"desktop_widgets"});
          const toml::table* held = node != nullptr ? node->as_table() : nullptr;
          toml::table section = held != nullptr ? *held : toml::table{};
          section.insert_or_assign("schema_version", static_cast<std::int64_t>(state.schemaVersion));
          writePlacement(section, state.grid, state.widgets);
          draft.setTable({"desktop_widgets"}, std::move(section));
          draft.keepOutOfHistory();
          return true;
        },
        nullptr
    );
  }

  bool setLockscreenWidgetsState(ConfigService& config, const LockscreenWidgetsConfig& state) {
    return config.editOverrides(
        [&config, state](OverrideDraft& draft) {
          if (config.config().features.get<LockscreenWidgetsConfig>().schemaVersion > kDesktopWidgetsSchemaVersion) {
            return false;
          }
          if (keepsOldLayout(config, draft, "lockscreen_widgets", "lockscreen-widgets", [&config, state] {
                setLockscreenWidgetsState(config, state);
              })) {
            return true;
          }
          const toml::node* node = draft.find({"lockscreen_widgets"});
          const toml::table* held = node != nullptr ? node->as_table() : nullptr;
          toml::table section = held != nullptr ? *held : toml::table{};
          section.insert_or_assign("enabled", state.enabled);
          section.insert_or_assign("schema_version", static_cast<std::int64_t>(state.schemaVersion));
          writePlacement(section, state.grid, state.widgets);

          std::string error;
          const std::string without = config.buildFilesConfig(&error);
          if (error.empty()) {
            const toml::table base = toml::parse(without);
            dropSameAsBase(section, base["lockscreen_widgets"].as_table());
          }
          // Without it these widgets would read as an older form, whose first write is held for a copy.
          if (section.contains("widget")) {
            section.insert_or_assign("schema_version", static_cast<std::int64_t>(state.schemaVersion));
          }
          if (section.empty()) {
            draft.erase({"lockscreen_widgets"});
          } else {
            draft.setTable({"lockscreen_widgets"}, std::move(section));
          }
          draft.keepOutOfHistory();
          return true;
        },
        nullptr
    );
  }

} // namespace widgets
