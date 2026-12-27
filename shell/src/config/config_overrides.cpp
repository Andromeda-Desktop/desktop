#include "config/atomic_file.h"
#include "config/config_merge.h"
#include "config/config_service.h"
#include "config/config_validate.h"
#include "config/desktop_widget_form.h"
#include "config/safe_layer.h"
#include "config/schema/ranges.h"
#include "config/widget_config.h"
#include "core/files/resource_paths.h"
#include "core/input/key_chord.h"
#include "core/log.h"
#include "design_tokens.h"
#include "i18n/i18n.h"
#include "render/core/color.h"
#include "scripting/plugin_id.h"
#include "shell/settings/widget_settings_registry.h"
#include "theme/theme_store.h"
#include "util/file_utils.h"
#include "util/string_utils.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <ranges>
#include <set>
#include <sstream>
#include <type_traits>
#include <utility>
#include <vector>

using noctalia::config::changedValues;
using noctalia::config::kChangeJournalOwner;
using noctalia::config::parseStoredValue;
using noctalia::config::SettingChange;
using noctalia::config::storedNode;
using noctalia::config::wallClockMs;

namespace {
  constexpr Logger kLog("config");

  std::string overrideCacheKey(const std::vector<std::string>& path) {
    std::string key;
    for (const auto& part : path) {
      if (!key.empty()) {
        key.push_back('.');
      }
      key += part;
    }
    return key;
  }

  template <typename T, typename Equal>
  bool vectorEqual(const std::vector<T>& a, const std::vector<T>& b, Equal equal) {
    if (a.size() != b.size()) {
      return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
      if (!equal(a[i], b[i])) {
        return false;
      }
    }
    return true;
  }

  std::optional<double> numericWidgetSetting(const WidgetSettingValue& value) {
    if (const auto* i = std::get_if<std::int64_t>(&value)) {
      return static_cast<double>(*i);
    }
    if (const auto* d = std::get_if<double>(&value)) {
      return *d;
    }
    return std::nullopt;
  }

  bool widgetSettingEqual(const WidgetSettingValue& a, const WidgetSettingValue& b) {
    const auto aNum = numericWidgetSetting(a);
    const auto bNum = numericWidgetSetting(b);
    if (aNum.has_value() || bNum.has_value()) {
      return aNum.has_value() && bNum.has_value() && *aNum == *bNum;
    }
    if (a.index() != b.index()) {
      return false;
    }
    return std::visit(
        [&](const auto& av) {
          using T = std::decay_t<decltype(av)>;
          const auto* bv = std::get_if<T>(&b);
          return bv != nullptr && av == *bv;
        },
        a
    );
  }

  bool widgetSettingsEqual(
      const std::unordered_map<std::string, WidgetSettingValue>& a,
      const std::unordered_map<std::string, WidgetSettingValue>& b
  ) {
    if (a.size() != b.size()) {
      return false;
    }
    return std::ranges::all_of(a, [&](const auto& entry) {
      const auto& [key, value] = entry;
      const auto it = b.find(key);
      return it != b.end() && widgetSettingEqual(value, it->second);
    });
  }

  // PluginsConfig equality that compares the open-ended pluginSettings map with int/double coercion
  // (widgetSettingsEqual) instead of the defaulted operator==, same reason as widgets.
  bool pluginsConfigEqual(const PluginsConfig& a, const PluginsConfig& b) {
    if (a.sources != b.sources
        || a.enabled != b.enabled
        || a.autoUpdate != b.autoUpdate
        || a.pluginSettings.size() != b.pluginSettings.size()) {
      return false;
    }
    return std::ranges::all_of(a.pluginSettings, [&](const auto& entry) {
      const auto& [id, aMap] = entry;
      const auto it = b.pluginSettings.find(id);
      return it != b.pluginSettings.end() && widgetSettingsEqual(aMap, it->second);
    });
  }

  // Like DesktopWidgetState's defaulted operator==, but compares the settings map with int/double coercion
  // (widgetSettingsEqual) instead of exact variant equality.
  bool desktopWidgetEqual(const DesktopWidgetState& a, const DesktopWidgetState& b) {
    return a.id == b.id
        && a.type == b.type
        && a.outputName == b.outputName
        && a.cx == b.cx
        && a.cy == b.cy
        && a.placementWidth == b.placementWidth
        && a.placementHeight == b.placementHeight
        && a.boxWidth == b.boxWidth
        && a.boxHeight == b.boxHeight
        && a.rotationRad == b.rotationRad
        && a.flipX == b.flipX
        && a.flipY == b.flipY
        && a.enabled == b.enabled
        && widgetSettingsEqual(a.settings, b.settings);
  }

  bool gridWidgetEqual(const GridWidgetState& a, const GridWidgetState& b) {
    return a.id == b.id
        && a.type == b.type
        && a.outputName == b.outputName
        && a.spot == b.spot
        && a.enabled == b.enabled
        && widgetSettingsEqual(a.settings, b.settings);
  }

  bool desktopWidgetsConfigEqual(const DesktopWidgetsConfig& a, const DesktopWidgetsConfig& b) {
    return a.enabled == b.enabled
        && a.schemaVersion == b.schemaVersion
        && a.grid == b.grid
        && vectorEqual(a.widgets, b.widgets, gridWidgetEqual);
  }

  bool lockscreenWidgetsConfigEqual(const LockscreenWidgetsConfig& a, const LockscreenWidgetsConfig& b) {
    return a.enabled == b.enabled
        && a.schemaVersion == b.schemaVersion
        && a.grid == b.grid
        && vectorEqual(a.widgets, b.widgets, desktopWidgetEqual);
  }

  // Compares two bars ignoring their monitor-override lists (those are resolved + compared separately by
  // barConfigEqual). BarConfig's defaulted operator== covers every field, so new bar fields participate
  // automatically; no list to keep in sync here.
  bool barBaseConfigEqual(const BarConfig& a, const BarConfig& b) {
    BarConfig aa = a;
    BarConfig bb = b;
    aa.monitorOverrides.clear();
    bb.monitorOverrides.clear();
    return aa == bb;
  }

  bool barMonitorOverrideEqual(const BarConfig& base, const BarMonitorOverride& a, const BarMonitorOverride& b) {
    return a.match == b.match
        && barBaseConfigEqual(resolveBarMonitorOverride(base, a), resolveBarMonitorOverride(base, b));
  }

  bool barConfigEqual(const BarConfig& a, const BarConfig& b) {
    return barBaseConfigEqual(a, b)
        && vectorEqual(
               a.monitorOverrides, b.monitorOverrides,
               [&a](const BarMonitorOverride& lhs, const BarMonitorOverride& rhs) {
                 return barMonitorOverrideEqual(a, lhs, rhs);
               }
        );
  }

  bool widgetConfigEqual(const WidgetConfig& a, const WidgetConfig& b) {
    return a.type == b.type && widgetSettingsEqual(a.settings, b.settings) && a.tables == b.tables;
  }

  bool widgetMapEqual(
      const std::unordered_map<std::string, WidgetConfig>& a, const std::unordered_map<std::string, WidgetConfig>& b
  ) {
    if (a.size() != b.size()) {
      return false;
    }
    return std::ranges::all_of(a, [&](const auto& entry) {
      const auto& [key, value] = entry;
      const auto it = b.find(key);
      return it != b.end() && widgetConfigEqual(value, it->second);
    });
  }

  bool isWidgetSettingOverridePath(const std::vector<std::string>& path) {
    return path.size() == 3 && path[0] == "widget";
  }

  bool isPluginSettingOverridePath(const std::vector<std::string>& path) {
    // {"plugin_settings", pluginId, key}; pluginId is "author/plugin".
    return path.size() == 3 && path[0] == "plugin_settings";
  }

  // Override-effectiveness equality. Every config section uses its compiler-generated operator== (exact
  // member-wise compare) so that adding a field cannot silently break override persistence. The only
  // exceptions are the sections whose comparison carries semantics operator== can't express:
  //   - bars: monitor overrides are resolved + clamped before comparing (barConfigEqual)
  //   - widgets / desktop widgets: settings compared with int/double coercion (widgetMapEqual / desktopWidgetEqual)
  bool configEqual(const Config& a, const Config& b) {
    return vectorEqual(a.bars, b.bars, barConfigEqual)
        && widgetMapEqual(a.widgets, b.widgets)
        && desktopWidgetsConfigEqual(a.desktopWidgets, b.desktopWidgets)
        && a.hotCorners == b.hotCorners
        && a.onScreenKeyboard == b.onScreenKeyboard
        && lockscreenWidgetsConfigEqual(a.lockscreenWidgets, b.lockscreenWidgets)
        && a.wallpaper == b.wallpaper
        && a.lockscreen == b.lockscreen
        && a.dock == b.dock
        && a.desktopIcons == b.desktopIcons
        && a.storage == b.storage
        && a.shell == b.shell
        && a.osd == b.osd
        && a.notification == b.notification
        && a.weather == b.weather
        && a.calendar == b.calendar
        && a.notes == b.notes
        && a.system == b.system
        && a.audio == b.audio
        && a.brightness == b.brightness
        && a.battery == b.battery
        && a.bluetooth == b.bluetooth
        && a.nightlight == b.nightlight
        && a.location == b.location
        && a.idle == b.idle
        && a.hooks == b.hooks
        && a.theme == b.theme
        && a.accessibility == b.accessibility
        && a.controlCenter == b.controlCenter
        && pluginsConfigEqual(a.plugins, b.plugins);
  }

  toml::table* ensureTable(toml::table& parent, std::string_view key) {
    if (auto* existing = parent.get_as<toml::table>(key)) {
      return existing;
    }
    auto [it, _] = parent.insert_or_assign(key, toml::table{});
    return it->second.as_table();
  }

  void insertWidgetSetting(toml::table& table, const std::string& key, const WidgetSettingValue& value) {
    std::visit(
        [&](const auto& concrete) {
          using T = std::decay_t<decltype(concrete)>;
          if constexpr (std::is_same_v<T, std::vector<std::string>>) {
            toml::array array;
            for (const auto& item : concrete) {
              array.push_back(item);
            }
            table.insert_or_assign(key, std::move(array));
          } else if constexpr (std::is_same_v<T, WidgetSettingStringMap>) {
            toml::table mapTable;
            std::vector<std::string> mapKeys;
            mapKeys.reserve(concrete.size());
            for (const auto& [mapKey, mapValue] : concrete) {
              (void)mapValue;
              mapKeys.push_back(mapKey);
            }
            std::ranges::sort(mapKeys);
            for (const auto& mapKey : mapKeys) {
              mapTable.insert_or_assign(mapKey, concrete.at(mapKey));
            }
            table.insert_or_assign(key, std::move(mapTable));
          } else {
            table.insert_or_assign(key, concrete);
          }
        },
        value
    );
  }

  void insertPlacement(toml::table& widgetTable, const GridWidgetState& widget) {
    noctalia::config::writeDesktopSpot(widgetTable, widget.spot);
  }

  void insertPlacement(toml::table& widgetTable, const DesktopWidgetState& widget) {
    widgetTable.insert_or_assign("cx", static_cast<double>(widget.cx));
    widgetTable.insert_or_assign("cy", static_cast<double>(widget.cy));
    widgetTable.insert_or_assign("placement_width", static_cast<double>(widget.placementWidth));
    widgetTable.insert_or_assign("placement_height", static_cast<double>(widget.placementHeight));
    widgetTable.insert_or_assign("box_width", static_cast<double>(widget.boxWidth));
    widgetTable.insert_or_assign("box_height", static_cast<double>(widget.boxHeight));
    widgetTable.insert_or_assign("rotation", static_cast<double>(widget.rotationRad));
    if (widget.flipX) {
      widgetTable.insert_or_assign("flip_x", true);
    }
    if (widget.flipY) {
      widgetTable.insert_or_assign("flip_y", true);
    }
  }

  template <typename Widget> toml::table desktopWidgetTable(const Widget& widget) {
    toml::table widgetTable;
    widgetTable.insert_or_assign("type", widget.type);
    widgetTable.insert_or_assign("output", widget.outputName);
    insertPlacement(widgetTable, widget);
    if (!widget.enabled) {
      widgetTable.insert_or_assign("enabled", false);
    }
    if (!widget.settings.empty()) {
      toml::table settingsTable;
      for (const auto& [key, value] : widget.settings) {
        insertWidgetSetting(settingsTable, key, value);
      }
      widgetTable.insert_or_assign("settings", std::move(settingsTable));
    }
    return widgetTable;
  }

  void insertOverrideValue(toml::table& table, std::string_view key, const ConfigOverrideValue& value) {
    std::visit(
        [&](const auto& concrete) {
          using T = std::decay_t<decltype(concrete)>;
          if constexpr (std::is_same_v<T, std::vector<std::string>>) {
            toml::array array;
            for (const auto& item : concrete) {
              array.push_back(item);
            }
            table.insert_or_assign(key, std::move(array));
          } else if constexpr (std::is_same_v<T, std::vector<SessionPanelActionConfig>>) {
            toml::array array;
            for (const auto& item : concrete) {
              if (item.action.empty()) {
                continue;
              }
              toml::table row;
              row.insert_or_assign("action", item.action);
              row.insert_or_assign("enabled", item.enabled);
              if (item.command.has_value() && !item.command->empty()) {
                row.insert_or_assign("command", *item.command);
              }
              if (item.label.has_value() && !item.label->empty()) {
                row.insert_or_assign("label", *item.label);
              }
              if (item.glyph.has_value() && !item.glyph->empty()) {
                row.insert_or_assign("glyph", *item.glyph);
              }
              row.insert_or_assign("variant", std::string(enumToKey(kSessionActionButtonVariants, item.variant)));
              if (item.shortcut.has_value()) {
                row.insert_or_assign("shortcut", keyChordToString(*item.shortcut));
              }
              if (item.lockscreenShortcut.has_value()) {
                row.insert_or_assign("lockscreen_shortcut", keyChordToString(*item.lockscreenShortcut));
              }
              array.push_back(std::move(row));
            }
            table.insert_or_assign(key, std::move(array));
          } else if constexpr (std::is_same_v<T, std::vector<BarCapsuleGroupStyle>>) {
            toml::array array;
            for (const auto& item : concrete) {
              if (item.id.empty()) {
                continue;
              }
              toml::table row;
              row.insert_or_assign("id", item.id);
              row.insert_or_assign("enabled", item.enabled);
              toml::array members;
              for (const auto& member : item.members) {
                members.push_back(member);
              }
              row.insert_or_assign("members", std::move(members));
              row.insert_or_assign("fill", colorSpecToConfigString(item.fill));
              if (item.borderSpecified) {
                row.insert_or_assign(
                    "border", item.border.has_value() ? colorSpecToConfigString(*item.border) : std::string{}
                );
              }
              row.insert_or_assign("border_width", static_cast<double>(item.borderWidth));
              if (item.foreground.has_value()) {
                row.insert_or_assign("foreground", colorSpecToConfigString(*item.foreground));
              }
              row.insert_or_assign("padding", static_cast<double>(item.padding));
              if (item.radius.has_value()) {
                row.insert_or_assign("radius", static_cast<double>(*item.radius));
              }
              row.insert_or_assign("opacity", static_cast<double>(item.opacity));
              row.insert_or_assign("accordion", item.accordion);
              row.insert_or_assign(
                  "accordion_direction", std::string(enumToKey(kBarAccordionDirections, item.accordionDirection))
              );
              if (item.accordionDelayMs.has_value()) {
                row.insert_or_assign("accordion_delay_ms", static_cast<std::int64_t>(*item.accordionDelayMs));
              }
              if (item.widgetSpacing.has_value()) {
                row.insert_or_assign("widget_spacing", static_cast<std::int64_t>(*item.widgetSpacing));
              }
              array.push_back(std::move(row));
            }
            table.insert_or_assign(key, std::move(array));
          } else if constexpr (std::is_same_v<T, std::vector<IdleBehaviorConfig>>) {
            toml::table behaviorTable;
            toml::array behaviorOrder;
            for (const auto& item : concrete) {
              if (item.name.empty()) {
                continue;
              }
              toml::table row;
              row.insert_or_assign("enabled", item.enabled);
              row.insert_or_assign("timeout", item.timeoutSeconds);
              if (item.lockedTimeoutSeconds > 0.0) {
                row.insert_or_assign("locked_timeout", item.lockedTimeoutSeconds);
              }
              if (item.power != "any") {
                row.insert_or_assign("power", item.power);
              }
              if (!item.action.empty()) {
                row.insert_or_assign("action", item.action);
              }
              if (!item.command.empty()) {
                row.insert_or_assign("command", item.command);
              }
              if (!item.resumeCommand.empty()) {
                row.insert_or_assign("resume_command", item.resumeCommand);
              }
              if (item.action == "suspend" && !item.lockBeforeSuspend) {
                row.insert_or_assign("lock_before_suspend", false);
              }
              behaviorTable.insert_or_assign(item.name, std::move(row));
              behaviorOrder.push_back(item.name);
            }
            table.insert_or_assign(key, std::move(behaviorTable));
            // Preserve user-defined behavior list order (table iteration order is not
            // a reliable ordering source after round-trips).
            if (key == "behavior") {
              table.insert_or_assign("behavior_order", std::move(behaviorOrder));
            }
          } else if constexpr (std::is_same_v<T, std::vector<NotificationFilterConfig>>) {
            toml::table filterTable;
            toml::array filterOrder;
            for (const auto& item : concrete) {
              if (item.name.empty()) {
                continue;
              }
              toml::table row;
              row.insert_or_assign("enabled", item.enabled);
              if (!item.match.empty()) {
                row.insert_or_assign("match", item.match);
              }
              if (!item.matchContent.empty()) {
                row.insert_or_assign("match_content", item.matchContent);
              }
              row.insert_or_assign("show_toast", item.showToast);
              row.insert_or_assign("save_history", item.saveHistory);
              row.insert_or_assign("play_sound", item.playSound);
              row.insert_or_assign("bypass_dnd", item.bypassDnd);
              row.insert_or_assign("allow_permanent", item.allowPermanent);
              if (item.overrideDuration.has_value()) {
                row.insert_or_assign("override_duration", static_cast<std::int64_t>(*item.overrideDuration));
              }
              if (!item.allowedUrgencies.empty()) {
                toml::array urgencies;
                for (const auto& urgency : item.allowedUrgencies) {
                  urgencies.push_back(urgency);
                }
                row.insert_or_assign("allowed_urgencies", std::move(urgencies));
              }
              filterTable.insert_or_assign(item.name, std::move(row));
              filterOrder.push_back(item.name);
            }
            table.insert_or_assign(key, std::move(filterTable));
            if (key == "filter") {
              table.insert_or_assign("filter_order", std::move(filterOrder));
            }
          } else {
            table.insert_or_assign(key, concrete);
          }
        },
        value
    );
  }

  std::vector<std::string> barOrderNames(const std::vector<BarConfig>& bars) {
    std::vector<std::string> order;
    order.reserve(bars.size());
    for (const auto& bar : bars) {
      order.push_back(bar.name);
    }
    return order;
  }

  bool setBarOverrideOrder(toml::table& root, const std::vector<std::string>& order) {
    auto* barRoot = ensureTable(root, "bar");
    if (barRoot == nullptr) {
      return false;
    }
    insertOverrideValue(*barRoot, "order", order);
    return true;
  }

  const toml::node* findOverrideNode(const toml::table& root, const std::vector<std::string>& path) {
    const toml::table* table = &root;
    for (std::size_t i = 0; i < path.size(); ++i) {
      if (i + 1 == path.size()) {
        return table->get(path[i]);
      }
      const auto* next = table->get_as<toml::table>(path[i]);
      if (next == nullptr) {
        return nullptr;
      }
      table = next;
    }
    return nullptr;
  }

  // Copies the node at `path` from `from` into `to`, making the tables on the way; false when `from` has none.
  bool copyOverrideNode(const toml::table& from, toml::table& to, const std::vector<std::string>& path) {
    const toml::node* node = findOverrideNode(from, path);
    if (node == nullptr) {
      return false;
    }
    toml::table* table = &to;
    for (std::size_t i = 0; i + 1 < path.size(); ++i) {
      table = ensureTable(*table, path[i]);
      if (table == nullptr) {
        return false;
      }
    }
    node->visit([&](const auto& value) { table->insert_or_assign(path.back(), value); });
    return true;
  }

  void pruneEmptyOverrideTables(
      toml::table& root, const std::vector<std::string>& changedPath, std::size_t preserveDepth = 0
  ) {
    if (changedPath.size() < 2) {
      return;
    }

    for (std::size_t depth = changedPath.size() - 1; depth > 0; --depth) {
      if (preserveDepth > 0 && depth <= preserveDepth) {
        break;
      }

      toml::table* parent = &root;
      for (std::size_t i = 0; i + 1 < depth; ++i) {
        parent = parent->get_as<toml::table>(changedPath[i]);
        if (parent == nullptr) {
          return;
        }
      }

      auto* node = parent->get(changedPath[depth - 1]);
      auto* table = node != nullptr ? node->as_table() : nullptr;
      if (table == nullptr || !table->empty()) {
        break;
      }
      parent->erase(changedPath[depth - 1]);
    }
  }

  bool eraseOverridePath(toml::table& root, const std::vector<std::string>& path, std::size_t preserveDepth = 0) {
    if (path.empty()) {
      return false;
    }

    toml::table* table = &root;
    for (std::size_t i = 0; i + 1 < path.size(); ++i) {
      auto* next = table->get_as<toml::table>(path[i]);
      if (next == nullptr) {
        return false;
      }
      table = next;
    }

    if (table->erase(path.back()) == 0) {
      return false;
    }
    pruneEmptyOverrideTables(root, path, preserveDepth);
    return true;
  }

  // The types a theme-overrides value has.
  std::optional<ConfigOverrideValue> simpleOverrideValue(const toml::node& node) {
    if (const auto flag = node.value_exact<bool>()) {
      return *flag;
    }
    if (const auto number = node.value_exact<std::int64_t>()) {
      return *number;
    }
    if (const auto number = node.value_exact<double>()) {
      return *number;
    }
    if (const auto text = node.value_exact<std::string>()) {
      return *text;
    }
    return std::nullopt;
  }

  const BarConfig* findBarConfig(const Config& cfg, std::string_view name) {
    const auto it = std::ranges::find(cfg.bars, name, &BarConfig::name);
    return it != cfg.bars.end() ? &*it : nullptr;
  }

  const BarMonitorOverride* findBarMonitorOverride(const BarConfig& bar, std::string_view match) {
    const auto it = std::ranges::find(bar.monitorOverrides, match, &BarMonitorOverride::match);
    return it != bar.monitorOverrides.end() ? &*it : nullptr;
  }

  // {"bar", name, lane} or {"bar", name, "monitor", match, lane}, lane being a widget list.
  bool isBarLanePath(const std::vector<std::string>& path) {
    const bool barScope = path.size() == 3 && path[0] == "bar";
    const bool monitorScope = path.size() == 5 && path[0] == "bar" && path[2] == "monitor";
    if (!barScope && !monitorScope) {
      return false;
    }
    const std::string& lane = path.back();
    return lane == "start" || lane == "center" || lane == "end";
  }

  std::vector<std::string> capsuleGroupPathForBarLanePath(const std::vector<std::string>& lanePath) {
    std::vector<std::string> path(lanePath.begin(), lanePath.end() - 1);
    path.emplace_back("capsule_group");
    return path;
  }

  const std::vector<std::string>* barLaneWidgets(const Config& cfg, const std::vector<std::string>& lanePath) {
    const BarConfig* bar = findBarConfig(cfg, lanePath[1]);
    if (bar == nullptr) {
      return nullptr;
    }
    const std::string& lane = lanePath.back();
    if (lanePath.size() == 5) {
      const BarMonitorOverride* ovr = findBarMonitorOverride(*bar, lanePath[3]);
      if (ovr == nullptr) {
        return nullptr;
      }
      const std::optional<std::vector<std::string>>& laneOverride =
          lane == "start" ? ovr->startWidgets : (lane == "center" ? ovr->centerWidgets : ovr->endWidgets);
      if (laneOverride.has_value()) {
        return &*laneOverride;
      }
    }
    return lane == "start" ? &bar->startWidgets : (lane == "center" ? &bar->centerWidgets : &bar->endWidgets);
  }

  const std::vector<BarCapsuleGroupStyle>*
  barLaneCapsuleGroups(const Config& cfg, const std::vector<std::string>& lanePath) {
    const BarConfig* bar = findBarConfig(cfg, lanePath[1]);
    if (bar == nullptr) {
      return nullptr;
    }
    if (lanePath.size() == 5) {
      const BarMonitorOverride* ovr = findBarMonitorOverride(*bar, lanePath[3]);
      if (ovr != nullptr && ovr->widgetCapsuleGroups.has_value()) {
        return &*ovr->widgetCapsuleGroups;
      }
    }
    return &bar->widgetCapsuleGroups;
  }

  void collectLaneGroupIds(const std::vector<std::string>& lane, std::set<std::string>& out) {
    for (const std::string& entry : lane) {
      if (isCapsuleGroupToken(entry)) {
        out.insert(capsuleGroupTokenId(entry));
      }
    }
  }

  // Lane equality as the settings GUI presents it: the widget list plus the styles of the capsule
  // groups that list references. Groups the lane does not reference belong to another lane.
  bool barLaneContentEqual(const Config& a, const Config& b, const std::vector<std::string>& lanePath) {
    const std::vector<std::string>* laneA = barLaneWidgets(a, lanePath);
    const std::vector<std::string>* laneB = barLaneWidgets(b, lanePath);
    if (laneA == nullptr || laneB == nullptr) {
      return laneA == laneB;
    }
    if (*laneA != *laneB) {
      return false;
    }
    const std::vector<BarCapsuleGroupStyle>* groupsA = barLaneCapsuleGroups(a, lanePath);
    const std::vector<BarCapsuleGroupStyle>* groupsB = barLaneCapsuleGroups(b, lanePath);
    for (const std::string& entry : *laneA) {
      if (!isCapsuleGroupToken(entry)) {
        continue;
      }
      const std::string id = capsuleGroupTokenId(entry);
      const auto findGroup = [&id](const std::vector<BarCapsuleGroupStyle>* groups) -> const BarCapsuleGroupStyle* {
        if (groups == nullptr) {
          return nullptr;
        }
        const auto it = std::ranges::find(*groups, id, &BarCapsuleGroupStyle::id);
        return it != groups->end() ? &*it : nullptr;
      };
      const BarCapsuleGroupStyle* groupA = findGroup(groupsA);
      const BarCapsuleGroupStyle* groupB = findGroup(groupsB);
      if (groupA == nullptr || groupB == nullptr) {
        if (groupA != groupB) {
          return false;
        }
        continue;
      }
      if (*groupA != *groupB) {
        return false;
      }
    }
    return true;
  }

  bool overridePresenceIsSemantic(const std::vector<std::string>& path) {
    if (path.size() == 3 && path[0] == "widget" && path[2] == "type") {
      return true;
    }
    if (path.size() != 5 || path[0] != "bar" || path[2] != "monitor") {
      return false;
    }
    const auto& key = path[4];
    return key == "start" || key == "center" || key == "end";
  }

} // namespace

ConfigChangeSet computeConfigChangeSet(const Config& prev, const Config& next) {
  return ConfigChangeSet{
      .bars = !vectorEqual(prev.bars, next.bars, barConfigEqual),
      .widgets = !widgetMapEqual(prev.widgets, next.widgets),
      .desktopWidgets = !desktopWidgetsConfigEqual(prev.desktopWidgets, next.desktopWidgets),
      .lockscreenWidgets = !lockscreenWidgetsConfigEqual(prev.lockscreenWidgets, next.lockscreenWidgets),
      .wallpaper = !(prev.wallpaper == next.wallpaper),
      .lockscreen = !(prev.lockscreen == next.lockscreen),
      .dock = !(prev.dock == next.dock),
      .shell = !(prev.shell == next.shell),
      .osd = !(prev.osd == next.osd),
      .notification = !(prev.notification == next.notification),
      .weather = !(prev.weather == next.weather),
      .calendar = !(prev.calendar == next.calendar),
      .notes = !(prev.notes == next.notes),
      .system = !(prev.system == next.system),
      .audio = !(prev.audio == next.audio),
      .brightness = !(prev.brightness == next.brightness),
      .battery = !(prev.battery == next.battery),
      .bluetooth = !(prev.bluetooth == next.bluetooth),
      .nightlight = !(prev.nightlight == next.nightlight),
      .location = !(prev.location == next.location),
      .idle = !(prev.idle == next.idle),
      .hooks = !(prev.hooks == next.hooks),
      .theme = !(prev.theme == next.theme),
      .controlCenter = !(prev.controlCenter == next.controlCenter),
      .plugins = !pluginsConfigEqual(prev.plugins, next.plugins),
      .hotCorners = !(prev.hotCorners == next.hotCorners),
      .onScreenKeyboard = !(prev.onScreenKeyboard == next.onScreenKeyboard),
      .storage = !(prev.storage == next.storage),
      .accessibility = !(prev.accessibility == next.accessibility),
  };
}

void ConfigService::setPluginEnabled(std::string_view pluginId, bool enabled) {
  if (deferWhileOverridesUnsettled([this, pluginId = std::string(pluginId), enabled] {
        setPluginEnabled(pluginId, enabled);
      })) {
    return;
  }
  if (!scripting::isValidPluginId(pluginId)) {
    return;
  }
  if (m_overridesPath.empty()) {
    return;
  }

  const std::string id(pluginId);
  std::vector<std::string> next = safe_layer::active() ? m_savedPlugins : m_config.plugins.enabled;
  const bool currentlyEnabled = std::ranges::contains(next, id);

  if (enabled) {
    if (currentlyEnabled) {
      return; // already enabled
    }
    next.push_back(id);
  } else {
    if (!currentlyEnabled) {
      return; // already disabled
    }
    std::erase(next, id);
  }

  toml::array enabledArray;
  for (const auto& plugin : next) {
    enabledArray.push_back(plugin);
  }
  auto* pluginsTbl = ensureTable(m_overridesTable, "plugins");
  pluginsTbl->insert_or_assign("enabled", std::move(enabledArray));

  if (!writeOverridesToFile()) {
    kLog.warn("failed to write {}", m_overridesPath);
    return;
  }
  loadAll();
  fireReloadCallbacks();
}

void ConfigService::addPluginSource(const PluginSourceConfig& source) {
  if (deferWhileOverridesUnsettled([this, source] { addPluginSource(source); })) {
    return;
  }
  if (m_overridesPath.empty() || !isValidPluginSourceName(source.name)) {
    return;
  }

  const auto sourceTable = [](const PluginSourceConfig& src) {
    toml::table entry;
    entry.insert_or_assign("name", src.name);
    entry.insert_or_assign("kind", std::string(enumToKey(kPluginSourceKinds, src.kind)));
    entry.insert_or_assign("location", src.location);
    if (!src.enabled) {
      entry.insert_or_assign("enabled", false);
    }
    return entry;
  };

  auto* pluginsTbl = ensureTable(m_overridesTable, "plugins");
  auto* arr = pluginsTbl->get_as<toml::array>("source");
  bool sourceWritten = false;
  if (arr == nullptr) {
    toml::array seededSources;
    for (const auto& existing : m_config.plugins.sources) {
      if (!isValidPluginSourceName(existing.name)) {
        continue;
      }
      seededSources.push_back(sourceTable(existing.name == source.name ? source : existing));
      sourceWritten = sourceWritten || existing.name == source.name;
    }
    auto [it, _] = pluginsTbl->insert_or_assign("source", std::move(seededSources));
    arr = it->second.as_array();
  }

  if (!sourceWritten) {
    // A source name is an identity, not a duplicate key. Replace any existing entry
    // in place: source order is precedence, so toggling enabled must not move the
    // source to the end. Append only when the name isn't present yet.
    bool replaced = false;
    for (auto it = arr->begin(); it != arr->end(); ++it) {
      const auto* tbl = it->as_table();
      const auto name = tbl != nullptr ? (*tbl)["name"].value<std::string>() : std::nullopt;
      if (name && *name == source.name) {
        arr->replace(it, sourceTable(source));
        replaced = true;
        break;
      }
    }
    if (!replaced) {
      arr->push_back(sourceTable(source));
    }
  }

  if (!writeOverridesToFile()) {
    kLog.warn("failed to write {}", m_overridesPath);
    return;
  }  loadAll();
  fireReloadCallbacks();
}

void ConfigService::removePluginSource(std::string_view name) {
  if (deferWhileOverridesUnsettled([this, name = std::string(name)] { removePluginSource(name); })) {
    return;
  }
  if (m_overridesPath.empty()) {
    return;
  }
  auto* pluginsTbl = m_overridesTable.get_as<toml::table>("plugins");
  if (pluginsTbl == nullptr) {
    return;
  }
  auto* arr = pluginsTbl->get_as<toml::array>("source");
  if (arr == nullptr) {
    return;
  }

  bool removed = false;
  for (auto it = arr->begin(); it != arr->end();) {
    const auto* tbl = it->as_table();
    const auto entryName = tbl != nullptr ? (*tbl)["name"].value<std::string>() : std::nullopt;
    if (entryName && *entryName == name) {
      it = arr->erase(it);
      removed = true;
    } else {
      ++it;
    }
  }
  if (!removed) {
    return;
  }

  if (!writeOverridesToFile()) {
    kLog.warn("failed to write {}", m_overridesPath);
    return;
  }  loadAll();
  fireReloadCallbacks();
}

void ConfigService::adoptThemeMode(ThemeMode mode) { decideThemeMode(mode, shellThemeMode(m_config.theme)); }

void ConfigService::decideThemeMode(ThemeMode mode, ThemeMode before) {
  if (m_dirs != nullptr) {
    m_dirs->processEvents();
  }
  const auto later = [this, mode, before] { decideThemeMode(mode, before); };
  if (m_pendingWatchReload != WatchReload::None) {
    m_deferredMutations.emplace_back(later);
    return;
  }
  if (deferWhileOverridesUnsettled(later)) {
    return;
  }
  const ThemeMode now = shellThemeMode(m_config.theme);
  const bool adopted = now == before && now != mode;
  if (m_themeModeDecided) {
    m_themeModeDecided(adopted);
  }
  if (adopted) {
    setThemeMode(mode);
  }
}

void ConfigService::setThemeMode(ThemeMode mode) {
  if (deferWhileOverridesUnsettled([this, mode] { setThemeMode(mode); })) {
    return;
  }
  if (m_overridesPath.empty()) {
    return;
  }

  auto* themeTbl = ensureTable(m_overridesTable, "theme");
  themeTbl->insert_or_assign("mode", std::string(enumToKey(kThemeModes, mode)));
  // A light/dark switch is for the whole desktop: a pinned shell mode would leave panels and Settings unchanged.
  themeTbl->erase("shell_mode");

  if (!writeOverridesToFile()) {
    kLog.warn("failed to write {}", m_overridesPath);
    return;
  }

  // Rebuild Config and fan out reload callbacks so ThemeService transitions.
  loadAll();
  fireReloadCallbacks();
}


void ConfigService::setDockEnabled(bool enabled) {
  if (deferWhileOverridesUnsettled([this, enabled] { setDockEnabled(enabled); })) {
    return;
  }
  if (m_overridesPath.empty()) {
    return;
  }

  auto* dockTbl = ensureTable(m_overridesTable, "dock");
  const auto existing = (*dockTbl)["enabled"].value<bool>();
  if (existing.has_value() && *existing == enabled && m_config.dock.enabled == enabled) {
    return;
  }

  dockTbl->insert_or_assign("enabled", enabled);

  if (!writeOverridesToFile()) {
    kLog.warn("failed to write {}", m_overridesPath);
    return;
  }

  loadAll();
  fireReloadCallbacks();
}

void ConfigService::setPluginsAutoUpdate(PluginAutoUpdateMode mode) {
  if (deferWhileOverridesUnsettled([this, mode] { setPluginsAutoUpdate(mode); })) {
    return;
  }
  if (m_overridesPath.empty()) {
    return;
  }

  auto* pluginsTbl = ensureTable(m_overridesTable, "plugins");
  const auto existingKey = (*pluginsTbl)["auto_update"].value<std::string>();
  const auto existingMode = existingKey.has_value() ? enumFromKey(kPluginAutoUpdateModes, *existingKey) : std::nullopt;
  if (existingMode.has_value() && *existingMode == mode && m_config.plugins.autoUpdate == mode) {
    return;
  }

  pluginsTbl->insert_or_assign("auto_update", std::string(enumToKey(kPluginAutoUpdateModes, mode)));

  if (!writeOverridesToFile()) {
    kLog.warn("failed to write {}", m_overridesPath);
    return;
  }

  loadAll();
  fireReloadCallbacks();
}

namespace {

  template <typename Widget>
  void writeWidgetsPlacementToTable(
      toml::table& sectionTbl, const DesktopWidgetsGridState& grid, const std::vector<Widget>& widgets
  ) {
    toml::table gridTable;
    gridTable.insert_or_assign("visible", grid.visible);
    gridTable.insert_or_assign("cell_size", static_cast<std::int64_t>(grid.cellSize));
    gridTable.insert_or_assign("major_interval", static_cast<std::int64_t>(grid.majorInterval));
    sectionTbl.insert_or_assign("grid", std::move(gridTable));

    toml::table widgetTable;
    toml::array widgetOrder;
    for (const auto& widget : widgets) {
      if (widget.id.empty() || widget.type.empty()) {
        continue;
      }
      widgetTable.insert_or_assign(widget.id, desktopWidgetTable(widget));
      widgetOrder.push_back(widget.id);
    }
    sectionTbl.insert_or_assign("widget", std::move(widgetTable));
    sectionTbl.insert_or_assign("widget_order", std::move(widgetOrder));
  }

  // Erases the keys of `section` that say what `base` already says; an empty list says what a missing one does.
  void dropSameAsBase(toml::table& section, const toml::table* base) {
    const auto only = [](const toml::table* table, const std::string& key) {
      toml::table out;
      const toml::node* node = table != nullptr ? table->get(key) : nullptr;
      if (node != nullptr) {
        node->visit([&](const auto& value) {
          if constexpr (requires { value.empty(); value.begin(); }) {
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

bool ConfigService::setDesktopWidgetsState(const DesktopWidgetsConfig& desktopWidgets) {
  if (deferWhileOverridesUnsettled([this, desktopWidgets] { setDesktopWidgetsState(desktopWidgets); })) {
    return true;
  }
  // The widget editor has its own undo, and the shell seeds the layout itself.
  const JournalPause pause(*this);
  if (m_overridesPath.empty()) {
    return false;
  }
  // A layout from a newer release holds forms this one does not know: it is never overwritten.
  if (m_config.desktopWidgets.schemaVersion > kDesktopWidgetsSchemaVersion) {
    return false;
  }
  if (m_copyingWidgets) {
    m_widgetsAfterCopy = desktopWidgets;
    return true;
  }
  if (copyOldDesktopWidgets(desktopWidgets)) {
    return true;
  }

  toml::table next = m_overridesTable;
  auto* desktopWidgetsTbl = ensureTable(next, "desktop_widgets");
  if (desktopWidgetsTbl == nullptr) {
    return false;
  }

  desktopWidgetsTbl->insert_or_assign("schema_version", static_cast<std::int64_t>(desktopWidgets.schemaVersion));
  writeWidgetsPlacementToTable(*desktopWidgetsTbl, desktopWidgets.grid, desktopWidgets.widgets);

  return commitOverrideTable(std::move(next), nullptr);
}

bool ConfigService::desktopWidgetsInOverrides() const {
  const toml::table* section = m_overridesTable["desktop_widgets"].as_table();
  return section != nullptr && (section->contains("widget") || section->contains("widget_order"));
}

bool ConfigService::copyOldDesktopWidgets(const DesktopWidgetsConfig& next) {
  const toml::table* section = m_overridesTable["desktop_widgets"].as_table();
  if (section == nullptr) {
    return false;
  }
  const toml::table* widgets = (*section)["widget"].as_table();
  const std::int64_t version = (*section)["schema_version"].value_or(std::int64_t{2});
  if (widgets == nullptr || widgets->empty() || version >= kDesktopWidgetsSchemaVersion) {
    return false;
  }
  const auto path = std::filesystem::path(m_overridesPath).parent_path() / "desktop-widgets-v2.toml";
  std::error_code ec;
  if (andromeda::pendingFileText(path) || std::filesystem::exists(path, ec)) {
    return false;
  }

  toml::table copy;
  copy.insert_or_assign("desktop_widgets", *section);
  std::ostringstream out;
  out << toml::toml_formatter{copy, toml::toml_formatter::default_flags & ~toml::format_flags::allow_literal_strings};
  m_copyingWidgets = true;
  m_widgetsAfterCopy = next;
  writeTextFileAtomicAsync(path, out.str(), std::nullopt, [this, alive = std::weak_ptr<int>(m_alive), path](bool ok) {
    if (alive.expired()) {
      return;
    }
    m_copyingWidgets = false;
    if (!ok) {
      m_overridesUnwritten = true;
      notifySaveFailed(path);
      return;
    }
    setDesktopWidgetsState(m_widgetsAfterCopy);
  });
  return true;
}

bool ConfigService::setLockscreenWidgetsState(const LockscreenWidgetsConfig& lockscreenWidgets) {
  if (deferWhileOverridesUnsettled([this, lockscreenWidgets] { setLockscreenWidgetsState(lockscreenWidgets); })) {
    return true;
  }
  // The widget editor has its own undo, and the shell seeds the layout itself.
  const JournalPause pause(*this);
  if (m_overridesPath.empty()) {
    return false;
  }

  toml::table next = m_overridesTable;
  auto* sectionTbl = ensureTable(next, "lockscreen_widgets");
  if (sectionTbl == nullptr) {
    return false;
  }

  sectionTbl->insert_or_assign("enabled", lockscreenWidgets.enabled);
  sectionTbl->insert_or_assign("schema_version", static_cast<std::int64_t>(lockscreenWidgets.schemaVersion));
  writeWidgetsPlacementToTable(*sectionTbl, lockscreenWidgets.grid, lockscreenWidgets.widgets);

  // The state keeps only what the config files and the built-in values do not give without it.
  std::string error;
  const std::string without = buildEffectiveConfigFromSources(m_configDir, "", &error);
  if (error.empty()) {
    const toml::table base = toml::parse(without);
    dropSameAsBase(*sectionTbl, base["lockscreen_widgets"].as_table());
    if (sectionTbl->empty()) {
      next.erase("lockscreen_widgets");
    }
  }

  return commitOverrideTable(std::move(next), nullptr);
}

void ConfigService::markSetupWizardCompleted() {
  if (m_setupMarkerPath.empty() || setupMarkerPresent()) {
    return;
  }

  // The bundled wallpaper is served via firstRunWallpaperPath() until setup
  // completes. Persist it so finishing the wizard does not clear the desktop.
  if (!hasConfiguredWallpaper()) {
    const auto bundled = paths::assetPath("andromeda-wallpaper.png");
    std::error_code ec;
    if (std::filesystem::exists(bundled, ec)) {
      setWallpaperPath(std::nullopt, bundled.string());
    }
  }

  writeTextFileAtomicAsync(m_setupMarkerPath, "", std::nullopt, [path = m_setupMarkerPath](bool ok) {
    if (!ok) {
      kLog.warn("failed to write {}", path);
    }
  });
}

bool ConfigService::hasOverride(const std::vector<std::string>& path) const {
  if (path.empty()) {
    return false;
  }
  if (path.front() == kThemeOverridesRoot) {
    std::vector<std::string> inFile = path;
    inFile.front() = "values";
    return findOverrideNode(m_themeOverridesTable, inFile) != nullptr;
  }
  return findOverrideNode(m_overridesTable, path) != nullptr;
}

bool ConfigService::hasEffectiveOverride(const std::vector<std::string>& path) const {
  if (!path.empty() && path.front() == kThemeOverridesRoot) {
    return hasOverride(path);
  }
  if (path.empty() || findOverrideNode(m_overridesTable, path) == nullptr) {
    return false;
  }

  const std::string key = overrideCacheKey(path);
  if (const auto it = m_effectiveOverrideCache.find(key); it != m_effectiveOverrideCache.end()) {
    return it->second;
  }

  const bool effective = overridePathEffectiveInTable(path, m_overridesTable, &m_config);
  m_effectiveOverrideCache[key] = effective;
  return effective;
}

std::optional<Config> ConfigService::configWithoutOverride(const std::vector<std::string>& path) const {
  toml::table without = m_overridesTable;
  eraseOverridePath(without, path, overridePreserveDepthForPath(path));
  if (path.size() == 2 && path[0] == "idle" && path[1] == "behavior") {
    eraseOverridePath(without, {"idle", "behavior_order"}, overridePreserveDepthForPath(path));
  }
  return configForOverrides(without);
}

std::optional<Config> ConfigService::configWithoutOverrides() const { return configForOverrides(toml::table{}); }

bool ConfigService::hasEffectiveBarLaneOverride(const std::vector<std::string>& lanePath) const {
  if (!isBarLanePath(lanePath)) {
    return false;
  }
  if (hasEffectiveOverride(lanePath)) {
    return true;
  }

  // The lane list itself matches the config file, but a group token in it can still carry the
  // change: moving a widget into a lane's capsule group only edits the scope's capsule_group array.
  const std::vector<std::string> groupPath = capsuleGroupPathForBarLanePath(lanePath);
  if (findOverrideNode(m_overridesTable, groupPath) == nullptr) {
    return false;
  }

  const std::string key = "lane:" + overrideCacheKey(lanePath);
  if (const auto it = m_effectiveOverrideCache.find(key); it != m_effectiveOverrideCache.end()) {
    return it->second;
  }

  toml::table without = m_overridesTable;
  eraseOverridePath(without, lanePath, overridePreserveDepthForPath(lanePath));
  eraseOverridePath(without, groupPath, overridePreserveDepthForPath(groupPath));
  const auto baseline = configForOverrides(without);
  const bool effective = !baseline.has_value() || !barLaneContentEqual(m_config, *baseline, lanePath);
  m_effectiveOverrideCache[key] = effective;
  return effective;
}

std::size_t ConfigService::overridePreserveDepthForPath(const std::vector<std::string>& path) const {
  if (path.size() > 4 && path[0] == "bar" && path[2] == "monitor" && isOverrideOnlyMonitorOverride(path[1], path[3])) {
    return 4;
  }
  if (path.size() > 4 && path[0] == "wallpaper" && path[2] == "monitor" && !path[3].empty()) {
    return 4;
  }
  if (path.size() > 2 && path[0] == "bar" && isOverrideOnlyBar(path[1])) {
    return 2;
  }
  return 0;
}

void ConfigService::reconcileCapsuleGroupOverrides(toml::table& candidate) const {
  const auto* barRoot = candidate.get_as<toml::table>("bar");
  if (barRoot == nullptr) {
    return;
  }

  // Scope = the table owning a capsule_group array: a bar, or one of its monitor overrides.
  std::vector<std::vector<std::string>> scopePaths;
  for (const auto& [barName, barNode] : *barRoot) {
    const auto* barTable = barNode.as_table();
    if (barTable == nullptr) {
      continue;
    }
    const std::string name(barName.str());
    if (barTable->contains("capsule_group")) {
      scopePaths.push_back({"bar", name, "capsule_group"});
    }
    const auto* monitorRoot = barTable->get_as<toml::table>("monitor");
    if (monitorRoot == nullptr) {
      continue;
    }
    for (const auto& [match, monitorNode] : *monitorRoot) {
      const auto* monitorTable = monitorNode.as_table();
      if (monitorTable != nullptr && monitorTable->contains("capsule_group")) {
        scopePaths.push_back({"bar", name, "monitor", std::string(match.str()), "capsule_group"});
      }
    }
  }
  if (scopePaths.empty()) {
    return;
  }

  const auto resolved = configForOverrides(candidate);
  const auto fileConfig = configForOverrides(toml::table{});
  if (!resolved.has_value() || !fileConfig.has_value()) {
    return;
  }

  for (const auto& path : scopePaths) {
    const BarConfig* bar = findBarConfig(*resolved, path[1]);
    const BarConfig* fileBar = findBarConfig(*fileConfig, path[1]);
    if (bar == nullptr || fileBar == nullptr) {
      continue;
    }

    const bool monitorScope = path.size() == 5;
    const BarMonitorOverride* ovr = monitorScope ? findBarMonitorOverride(*bar, path[3]) : nullptr;
    if (monitorScope && (ovr == nullptr || !ovr->widgetCapsuleGroups.has_value())) {
      continue;
    }
    const BarMonitorOverride* fileOvr = monitorScope ? findBarMonitorOverride(*fileBar, path[3]) : nullptr;

    const std::vector<BarCapsuleGroupStyle>& current =
        monitorScope ? *ovr->widgetCapsuleGroups : bar->widgetCapsuleGroups;
    const std::vector<BarCapsuleGroupStyle>& base = fileOvr != nullptr && fileOvr->widgetCapsuleGroups.has_value()
        ? *fileOvr->widgetCapsuleGroups
        : fileBar->widgetCapsuleGroups;
    const std::set<std::string> referenced =
        monitorScope ? capsuleGroupRefsForMonitorScope(*bar, *ovr) : capsuleGroupRefsForBarScope(*bar);

    const std::vector<BarCapsuleGroupStyle> reconciled = reconcileCapsuleGroups(current, base, referenced);
    if (reconciled == current) {
      continue;
    }
    if (reconciled == base) {
      eraseOverridePath(candidate, path, overridePreserveDepthForPath(path));
      continue;
    }
    toml::table* scopeTable = &candidate;
    for (std::size_t i = 0; i + 1 < path.size() && scopeTable != nullptr; ++i) {
      scopeTable = scopeTable->get_as<toml::table>(path[i]);
    }
    if (scopeTable != nullptr) {
      insertOverrideValue(*scopeTable, "capsule_group", reconciled);
    }
  }
}

std::optional<Config> ConfigService::configForOverrides(const toml::table& overrides) const {
  Config parsed;
  noctalia::config::seedBuiltinWidgets(parsed);

  auto mergeResult =
      noctalia::config::mergeConfigWithIncludes(m_configDir, noctalia::config::systemConfigDirs(m_configDir));
  toml::table merged = std::move(mergeResult.merged);
  if (!mergeResult.firstError.empty()) {
    kLog.warn(
        "skipping config error in effective override comparison: {}",
        mergeResult.firstErrorOrigin.prefixed(mergeResult.firstError)
    );
  }

  toml::table effectiveOverrides = overrides;
  noctalia::config::schema::Diagnostics migrationDiag;
  if (!effectiveOverrides.empty()) {
    const auto storedVersion = noctalia::config::storedConfigVersion(effectiveOverrides, migrationDiag);
    if (storedVersion.has_value()) {
      (void)noctalia::config::applyPendingConfigMigrations(effectiveOverrides, merged, *storedVersion, migrationDiag);
    }
  }
  if (migrationDiag.hasErrors()) {
    kLog.warn("effective override comparison rejected invalid config_version");
    return std::nullopt;
  }
  deepMerge(merged, effectiveOverrides);
  merged.erase(noctalia::config::kConfigVersionKey);
  noctalia::config::LegacyConfigIssues issues;
  noctalia::config::normalizeLegacyConfig(merged, issues);
  if (mergeResult.loadedFiles.empty() && overrides.empty()) {
    parsed.idle.behaviors = defaultIdleBehaviors();
    parsed.bars.push_back(BarConfig{});
    parsed.shell.session.actions = defaultSessionPanelActions();
    return parsed;
  }

  try {
    parseConfigTable(merged, parsed, false, false);
  } catch (const std::exception& e) {
    kLog.warn("effective override comparison parse failed: {}", e.what());
    return std::nullopt;
  }
  return parsed;
}

noctalia::config::schema::Diagnostics ConfigService::diagnosticsForOverrides(const toml::table& overrides) const {
  auto mergeResult =
      noctalia::config::mergeConfigWithIncludes(m_configDir, noctalia::config::systemConfigDirs(m_configDir));
  toml::table merged = std::move(mergeResult.merged);
  noctalia::config::ConfigOriginIndex origins = std::move(mergeResult.origins);
  noctalia::config::schema::Diagnostics diagnostics;
  if (!mergeResult.firstError.empty()) {
    diagnostics.fatalAt(std::move(mergeResult.firstErrorOrigin), "syntax", mergeResult.firstError, "config.syntax");
  }

  toml::table effectiveOverrides = overrides;
  if (!m_overridesPath.empty()) {
    origins.record(std::filesystem::path(m_overridesPath), overrides);
  }
  if (!effectiveOverrides.empty()) {
    const auto storedVersion = noctalia::config::storedConfigVersion(effectiveOverrides, diagnostics);
    if (storedVersion.has_value()) {
      (void)noctalia::config::applyPendingConfigMigrations(effectiveOverrides, merged, *storedVersion, diagnostics);
    }
  }
  deepMerge(merged, effectiveOverrides);
  merged.erase(noctalia::config::kConfigVersionKey);
  noctalia::config::LegacyConfigIssues issues;
  noctalia::config::normalizeLegacyConfig(merged, issues);
  for (const auto& issue : issues) {
    diagnostics.warn(issue.path, issue.message, "config.legacy");
  }
  origins.annotate(diagnostics);

  auto semantic = noctalia::config::validateMergedConfig(merged, origins);
  diagnostics.entries.insert(
      diagnostics.entries.end(), std::make_move_iterator(semantic.entries.begin()),
      std::make_move_iterator(semantic.entries.end())
  );
  return diagnostics;
}

bool ConfigService::insertValue(
    toml::table& table, const std::vector<std::string>& path, const ConfigOverrideValue& value
) {
  toml::table* at = &table;
  for (std::size_t i = 0; at != nullptr && i + 1 < path.size(); ++i) {
    at = ensureTable(*at, path[i]);
  }
  if (at == nullptr || path.empty()) {
    return false;
  }
  insertOverrideValue(*at, path.back(), value);
  return true;
}

bool ConfigService::validateOverrideMutation(const toml::table& candidateOverrides, const OverrideDiagnostics& known) {
  using Diagnostics = noctalia::config::schema::Diagnostics;
  m_lastMutationError.clear();
  if (!m_overridesParseError.empty()) {
    m_lastMutationError = m_overridesParseError.flatten(m_configDir);
    return false;
  }
  if (safe_layer::active()
      && safe_layer::layer().hidden(candidateOverrides) != safe_layer::layer().hidden(m_persistedOverridesTable)) {
    m_lastMutationError = i18n::tr("safe-mode.setting-is-off");
    return false;
  }

  try {
    std::optional<Diagnostics> computedCandidate;
    if (known.candidate == nullptr) {
      computedCandidate = diagnosticsForOverrides(candidateOverrides);
    }
    const Diagnostics& candidate = known.candidate != nullptr ? *known.candidate : *computedCandidate;
    const auto fatal = std::ranges::find_if(candidate.entries, [](const auto& entry) {
      return entry.severity == Diagnostics::Severity::Error
          && entry.recoveryScope == Diagnostics::RecoveryScope::Document;
    });
    if (fatal != candidate.entries.end()) {
      m_lastMutationError = fatal->describeShort(m_configDir);
      return false;
    }
    std::optional<Diagnostics> computedBaseline;
    if (known.baseline == nullptr) {
      computedBaseline = diagnosticsForOverrides(m_persistedOverridesTable);
    }
    const Diagnostics& baseline = known.baseline != nullptr ? *known.baseline : *computedBaseline;
    const auto introduced = candidate.introducedErrorsComparedTo(baseline);
    if (!introduced.entries.empty()) {
      const auto& entry = introduced.entries.front();
      m_lastMutationError = entry.describeShort(m_configDir);
      return false;
    }
  } catch (const std::exception& e) {
    m_lastMutationError = e.what();
    return false;
  }
  return true;
}

bool ConfigService::overridePathEffectiveInTable(
    const std::vector<std::string>& path, const toml::table& overrides, const Config* parsedWith
) const {
  if (path.empty() || findOverrideNode(overrides, path) == nullptr) {
    return false;
  }

  std::optional<Config> ownedWithOverride;
  if (parsedWith == nullptr) {
    ownedWithOverride = configForOverrides(overrides);
    if (!ownedWithOverride.has_value()) {
      return true;
    }
    parsedWith = &*ownedWithOverride;
  }

  toml::table withoutTable = overrides;
  eraseOverridePath(withoutTable, path, overridePreserveDepthForPath(path));
  auto withoutOverride = configForOverrides(withoutTable);
  if (!withoutOverride.has_value()) {
    return true;
  }

  if (isWidgetSettingOverridePath(path)) {
    return settings::widgetSettingOverrideIsEffective(path[1], path[2], *parsedWith, *withoutOverride);
  }

  if (isPluginSettingOverridePath(path)) {
    return settings::pluginSettingOverrideIsEffective(path[1], path[2], *parsedWith, *withoutOverride);
  }

  return !configEqual(*parsedWith, *withoutOverride);
}

bool ConfigService::isOverrideOnlyBar(std::string_view name) const {
  if (name.empty() || !hasOverride({"bar", std::string(name)})) {
    return false;
  }
  return !m_configFileBarNames.contains(std::string(name));
}

bool ConfigService::isOverrideOnlyCalendarAccount(std::string_view id) const {
  if (id.empty() || !hasOverride({"calendar", "account", std::string(id)})) {
    return false;
  }
  return !m_configFileCalendarAccountNames.contains(std::string(id));
}

bool ConfigService::canMoveBarOverride(std::string_view name, int direction) const {
  if (direction == 0 || name.empty()) {
    return false;
  }

  const auto barIt = std::ranges::find(m_config.bars, name, &BarConfig::name);
  if (barIt == m_config.bars.end()) {
    return false;
  }

  if (direction < 0) {
    return barIt != m_config.bars.begin();
  }

  return std::next(barIt) != m_config.bars.end();
}

bool ConfigService::canDeleteBarOverride(std::string_view name) const {
  return m_config.bars.size() > 1 && isOverrideOnlyBar(name);
}

bool ConfigService::isOverrideOnlyMonitorOverride(std::string_view barName, std::string_view match) const {
  if (barName.empty() || match.empty() || !hasOverride({"bar", std::string(barName), "monitor", std::string(match)})) {
    return false;
  }

  const auto barIt = m_configFileMonitorOverrideNames.find(std::string(barName));
  if (barIt == m_configFileMonitorOverrideNames.end()) {
    return true;
  }
  return !barIt->second.contains(std::string(match));
}

bool ConfigService::isOverrideOnlyDockMonitorOverride(std::string_view tableName) const {
  return !tableName.empty()
      && hasOverride({"dock", "monitor", std::string(tableName)})
      && !m_configFileDockMonitorOverrideNames.contains(std::string(tableName));
}

bool ConfigService::createBarOverride(std::string_view name) {
  if (deferWhileOverridesUnsettled([this, name = std::string(name)] { createBarOverride(name); })) {
    return true;
  }
  if (m_overridesPath.empty() || name.empty()) {
    return false;
  }

  for (const auto& bar : m_config.bars) {
    if (bar.name == name) {
      return false;
    }
  }

  auto* barRoot = ensureTable(m_overridesTable, "bar");
  if (barRoot == nullptr || barRoot->get(name) != nullptr) {
    return false;
  }

  if (m_configFileBarNames.empty()
      && barRoot->empty()
      && m_config.bars.size() == 1
      && m_config.bars.front().name == "default") {
    auto* defaultBar = ensureTable(*barRoot, "default");
    if (defaultBar == nullptr) {
      return false;
    }
    defaultBar->insert_or_assign("enabled", m_config.bars.front().enabled);
  }

  auto* barTbl = ensureTable(*barRoot, name);
  if (barTbl == nullptr) {
    return false;
  }
  barTbl->insert_or_assign("enabled", true);

  auto order = barOrderNames(m_config.bars);
  order.emplace_back(name);
  if (!setBarOverrideOrder(m_overridesTable, order)) {
    return false;
  }

  if (!writeOverridesToFile()) {
    kLog.warn("failed to write {}", m_overridesPath);
    return false;
  }
  loadAll();
  fireReloadCallbacks();
  return true;
}

bool ConfigService::moveBarOverride(std::string_view name, int direction) {
  if (deferWhileOverridesUnsettled([this, name = std::string(name), direction] { moveBarOverride(name, direction); })) {
    return true;
  }
  if (!canMoveBarOverride(name, direction)) {
    return false;
  }

  auto order = barOrderNames(m_config.bars);
  const auto currentIt = std::ranges::find(order, name);
  if (currentIt == order.end()) {
    return false;
  }

  if (direction < 0) {
    std::iter_swap(currentIt, std::prev(currentIt));
  } else {
    std::iter_swap(currentIt, std::next(currentIt));
  }

  if (!setBarOverrideOrder(m_overridesTable, order)) {
    return false;
  }

  if (!writeOverridesToFile()) {
    kLog.warn("failed to write {}", m_overridesPath);
    return false;
  }
  loadAll();
  fireReloadCallbacks();
  return true;
}

bool ConfigService::renameBarOverride(std::string_view oldName, std::string_view newName) {
  if (deferWhileOverridesUnsettled([this, oldName = std::string(oldName), newName = std::string(newName)] {
        renameBarOverride(oldName, newName);
      })) {
    return true;
  }
  if (oldName.empty() || newName.empty() || oldName == newName || !isOverrideOnlyBar(oldName)) {
    return false;
  }

  for (const auto& bar : m_config.bars) {
    if (bar.name == newName) {
      return false;
    }
  }

  auto order = barOrderNames(m_config.bars);
  for (auto& item : order) {
    if (item == oldName) {
      item = std::string(newName);
      break;
    }
  }
  if (!setBarOverrideOrder(m_overridesTable, order)) {
    return false;
  }
  // shell.panel_anchor_bar names a bar; follow the rename so panels keep opening.
  if (m_config.shell.panelAnchorBar == oldName) {
    auto* shellTbl = ensureTable(m_overridesTable, "shell");
    if (shellTbl == nullptr) {
      return false;
    }
    insertOverrideValue(*shellTbl, "panel_anchor_bar", std::string(newName));
  }

  return renameOverrideTable({"bar", std::string(oldName)}, {"bar", std::string(newName)});
}

bool ConfigService::deleteBarOverride(std::string_view name) {
  if (deferWhileOverridesUnsettled([this, name = std::string(name)] { deleteBarOverride(name); })) {
    return true;
  }
  if (!canDeleteBarOverride(name)) {
    return false;
  }
  auto order = barOrderNames(m_config.bars);
  std::erase(order, std::string(name));
  if (!setBarOverrideOrder(m_overridesTable, order)) {
    return false;
  }
  std::vector<std::vector<std::string>> clearPaths{{"bar", std::string(name)}};
  // shell.panel_anchor_bar names a bar; drop it with the bar so panels fall back to per-source resolution.
  if (m_config.shell.panelAnchorBar == name) {
    clearPaths.push_back({"shell", "panel_anchor_bar"});
  }
  bool changed = false;
  return clearOverrides(clearPaths, &changed) && changed;
}

bool ConfigService::createMonitorOverride(std::string_view barName, std::string_view match) {
  if (deferWhileOverridesUnsettled([this, barName = std::string(barName), match = std::string(match)] {
        createMonitorOverride(barName, match);
      })) {
    return true;
  }
  if (m_overridesPath.empty() || barName.empty() || match.empty()) {
    return false;
  }

  const auto barIt = std::ranges::find(m_config.bars, barName, &BarConfig::name);
  if (barIt == m_config.bars.end()) {
    return false;
  }
  const auto monitorIt = std::find_if(
      barIt->monitorOverrides.begin(), barIt->monitorOverrides.end(),
      [match](const BarMonitorOverride& ovr) { return ovr.match == match; }
  );
  if (monitorIt != barIt->monitorOverrides.end()) {
    return false;
  }

  auto* barRoot = ensureTable(m_overridesTable, "bar");
  if (barRoot == nullptr) {
    return false;
  }
  auto* barTbl = ensureTable(*barRoot, barName);
  if (barTbl == nullptr) {
    return false;
  }
  auto* monitorRoot = ensureTable(*barTbl, "monitor");
  if (monitorRoot == nullptr || monitorRoot->get(match) != nullptr) {
    return false;
  }
  if (ensureTable(*monitorRoot, match) == nullptr) {
    return false;
  }

  if (!writeOverridesToFile()) {
    kLog.warn("failed to write {}", m_overridesPath);
    return false;
  }
  loadAll();
  fireReloadCallbacks();
  return true;
}

bool ConfigService::renameMonitorOverride(
    std::string_view barName, std::string_view oldMatch, std::string_view newMatch
) {
  if (deferWhileOverridesUnsettled([this, barName = std::string(barName), oldMatch = std::string(oldMatch),
                                    newMatch = std::string(newMatch)] {
        renameMonitorOverride(barName, oldMatch, newMatch);
      })) {
    return true;
  }
  if (barName.empty()
      || oldMatch.empty()
      || newMatch.empty()
      || oldMatch == newMatch
      || !isOverrideOnlyMonitorOverride(barName, oldMatch)) {
    return false;
  }

  const auto barIt = std::ranges::find(m_config.bars, barName, &BarConfig::name);
  if (barIt == m_config.bars.end()) {
    return false;
  }
  const auto monitorIt = std::find_if(
      barIt->monitorOverrides.begin(), barIt->monitorOverrides.end(),
      [newMatch](const BarMonitorOverride& ovr) { return ovr.match == newMatch; }
  );
  if (monitorIt != barIt->monitorOverrides.end()) {
    return false;
  }

  return renameOverrideTable(
      {"bar", std::string(barName), "monitor", std::string(oldMatch)},
      {"bar", std::string(barName), "monitor", std::string(newMatch)}
  );
}

bool ConfigService::deleteMonitorOverride(std::string_view barName, std::string_view match) {
  if (deferWhileOverridesUnsettled([this, barName = std::string(barName), match = std::string(match)] {
        deleteMonitorOverride(barName, match);
      })) {
    return true;
  }
  if (!isOverrideOnlyMonitorOverride(barName, match)) {
    return false;
  }
  return clearOverride({"bar", std::string(barName), "monitor", std::string(match)});
}

bool ConfigService::createDockMonitorOverride(std::string_view match) {
  if (deferWhileOverridesUnsettled([this, match = std::string(match)] { createDockMonitorOverride(match); })) {
    return true;
  }
  if (m_overridesPath.empty() || match.empty()) {
    return false;
  }
  if (std::ranges::any_of(m_config.dock.monitorOverrides, [match](const DockMonitorOverride& override) {
        return override.tableName == match || override.match == match;
      })) {
    return false;
  }

  auto* dockRoot = ensureTable(m_overridesTable, "dock");
  if (dockRoot == nullptr) {
    return false;
  }
  auto* monitorRoot = ensureTable(*dockRoot, "monitor");
  if (monitorRoot == nullptr || monitorRoot->get(match) != nullptr) {
    return false;
  }
  if (ensureTable(*monitorRoot, match) == nullptr) {
    return false;
  }

  if (!writeOverridesToFile()) {
    kLog.warn("failed to write {}", m_overridesPath);
    return false;
  }
  loadAll();
  fireReloadCallbacks();
  return true;
}

bool ConfigService::renameDockMonitorOverride(std::string_view oldTableName, std::string_view newMatch) {
  if (deferWhileOverridesUnsettled([this, oldTableName = std::string(oldTableName), newMatch = std::string(newMatch)] {
        renameDockMonitorOverride(oldTableName, newMatch);
      })) {
    return true;
  }
  if (oldTableName.empty()
      || newMatch.empty()
      || oldTableName == newMatch
      || !isOverrideOnlyDockMonitorOverride(oldTableName)) {
    return false;
  }
  if (std::ranges::any_of(
          m_config.dock.monitorOverrides, [oldTableName, newMatch](const DockMonitorOverride& override) {
            return override.tableName != oldTableName && (override.tableName == newMatch || override.match == newMatch);
          }
      )) {
    return false;
  }
  return renameOverrideTable(
      {"dock", "monitor", std::string(oldTableName)}, {"dock", "monitor", std::string(newMatch)}
  );
}

bool ConfigService::deleteDockMonitorOverride(std::string_view tableName) {
  if (deferWhileOverridesUnsettled([this, tableName = std::string(tableName)] {
        deleteDockMonitorOverride(tableName);
      })) {
    return true;
  }
  if (!isOverrideOnlyDockMonitorOverride(tableName)) {
    return false;
  }
  return clearOverride({"dock", "monitor", std::string(tableName)});
}

bool ConfigService::deleteCalendarAccountOverride(std::string_view id) {
  if (deferWhileOverridesUnsettled([this, id = std::string(id)] { deleteCalendarAccountOverride(id); })) {
    return true;
  }
  if (!isOverrideOnlyCalendarAccount(id)) {
    return false;
  }
  return clearOverride({"calendar", "account", std::string(id)});
}

bool ConfigService::setOverride(const std::vector<std::string>& path, ConfigOverrideValue value) {
  return setOverride(path, std::move(value), nullptr);
}

bool ConfigService::validateOverride(
    const std::vector<std::string>& path, const ConfigOverrideValue& value, std::string* error
) {
  if (path.empty()) {
    if (error != nullptr) {
      *error = "invalid empty setting path";
    }
    return false;
  }
  if (path.front() == kThemeOverridesRoot) {
    const bool valid = path.size() >= 2 && editThemeOverrides({{path, value}}, {}).has_value();
    if (!valid && error != nullptr) {
      *error = m_lastMutationError;
    }
    return valid;
  }

  toml::table candidate = m_overridesTable;
  toml::table* table = &candidate;
  for (std::size_t i = 0; i + 1 < path.size(); ++i) {
    table = ensureTable(*table, path[i]);
    if (table == nullptr) {
      if (error != nullptr) {
        *error = "setting path conflicts with a non-table value";
      }
      return false;
    }
  }
  insertOverrideValue(*table, path.back(), value);
  const auto candidateDiagnostics = diagnosticsForOverrides(candidate);
  const std::string settingPath = overrideCacheKey(path);
  const auto fieldError = std::ranges::find_if(candidateDiagnostics.entries, [&](const auto& entry) {
    return entry.severity == noctalia::config::schema::Diagnostics::Severity::Error && entry.path == settingPath;
  });
  if (fieldError != candidateDiagnostics.entries.end()) {
    m_lastMutationError = fieldError->describeShort(m_configDir);
    if (error != nullptr) {
      *error = m_lastMutationError;
    }
    return false;
  }

  const bool valid = validateOverrideMutation(candidate, {.candidate = &candidateDiagnostics});
  if (!valid && error != nullptr) {
    *error = m_lastMutationError;
  }
  return valid;
}

bool ConfigService::setOverride(const std::vector<std::string>& path, ConfigOverrideValue value, bool* changed) {
  std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> overrides;
  overrides.emplace_back(path, std::move(value));
  return setOverrides(overrides, changed);
}

bool ConfigService::setOverrides(
    const std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>& overrides
) {
  return setOverrides(overrides, nullptr);
}

bool ConfigService::setOverrides(
    const std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>& overrides, bool* changed
) {
  if (changed != nullptr) {
    *changed = false;
  }
  if (m_overridesPath.empty() || overrides.empty()) {
    return false;
  }
  return mutateOverrides(overrides, {}, changed);
}

bool ConfigService::mutateOverrides(
    const std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>& overrides,
    const std::vector<std::vector<std::string>>& clearPaths, bool* changed, std::span<const OverrideStash> stashes
) {
  if (changed != nullptr) {
    *changed = false;
  }
  if (m_overridesPath.empty()) {
    return false;
  }

  const auto inThemeFile = [](const std::vector<std::string>& path) {
    return !path.empty() && path.front() == kThemeOverridesRoot;
  };
  if (std::ranges::any_of(overrides, inThemeFile, &std::pair<std::vector<std::string>, ConfigOverrideValue>::first) ||
      std::ranges::any_of(clearPaths, inThemeFile)) {
    std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> ownSets;
    std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> themeSets;
    std::vector<std::vector<std::string>> ownClears;
    std::vector<std::vector<std::string>> themeClears;
    for (const auto& entry : overrides) {
      (inThemeFile(entry.first) ? themeSets : ownSets).push_back(entry);
    }
    for (const auto& path : clearPaths) {
      (inThemeFile(path) ? themeClears : ownClears).push_back(path);
    }
    // Both halves pass their checks before either file is written; the theme write then fails only on disk.
    std::optional<ThemeOverridesEdit> themeEdit;
    if (!themeSets.empty() || !themeClears.empty()) {
      themeEdit = editThemeOverrides(themeSets, themeClears);
      if (!themeEdit) {
        return false;
      }
    }
    bool ownChanged = false;
    if (!mutateOverrides(ownSets, ownClears, &ownChanged, stashes)) {
      return false;
    }
    const bool themeChanged = themeEdit && themeEdit->changed;
    if (themeChanged) {
      writeThemeOverrides(std::move(*themeEdit));
      loadAll();
      fireReloadCallbacks();
    }
    if (changed != nullptr) {
      *changed = themeChanged || ownChanged;
    }
    return true;
  }

  if (deferWhileOverridesUnsettled([this, overrides, clearPaths,
                                    kept = std::vector<OverrideStash>(stashes.begin(), stashes.end())] {
        mutateOverrides(overrides, clearPaths, nullptr, kept);
      })) {
    return true;
  }

  const auto erasePath = [this](toml::table& table, const std::vector<std::string>& path) {
    const bool erased = eraseOverridePath(table, path, overridePreserveDepthForPath(path));
    if (erased && path.size() == 2 && path[0] == "idle" && path[1] == "behavior") {
      eraseOverridePath(table, {"idle", "behavior_order"}, overridePreserveDepthForPath(path));
    }
    return erased;
  };

  toml::table next = m_overridesTable;

  bool anyCleared = false;
  for (const auto& path : clearPaths) {
    if (path.empty()) {
      return false;
    }
    anyCleared = erasePath(next, path) || anyCleared;
  }

  for (const auto& [path, value] : overrides) {
    if (path.empty()) {
      return false;
    }

    toml::table* table = &next;
    for (std::size_t i = 0; i + 1 < path.size(); ++i) {
      table = ensureTable(*table, path[i]);
      if (table == nullptr) {
        return false;
      }
    }

    insertOverrideValue(*table, path.back(), value);
  }

  // An override that now matches the merged config carries no information; drop it so the file only
  // holds real deviations.
  for (const auto& [path, value] : overrides) {
    if (!overridePresenceIsSemantic(path) && !overridePathEffectiveInTable(path, next)) {
      erasePath(next, path);
    }
  }

  // Save copies the values the commit replaces; Restore puts saved values back over the commit's own.
  struct PendingStateSave {
    std::string owner;
    toml::table table;
  };
  std::vector<PendingStateSave> stateSaves;
  std::vector<std::string> stateClears;
  bool restored = false;
  for (const OverrideStash& stash : stashes) {
    if (stash.op == OverrideStash::Op::Save) {
      toml::table saved;
      for (const auto& path : stash.paths) {
        if (path.empty()) {
          return false;
        }
        copyOverrideNode(m_overridesTable, saved, path);
      }
      for (const auto& [path, value] : stash.outside) {
        if (path.empty()) {
          return false;
        }
        toml::table* table = &saved;
        for (std::size_t i = 0; i + 1 < path.size(); ++i) {
          table = ensureTable(*table, path[i]);
          if (table == nullptr) {
            return false;
          }
        }
        table->insert_or_assign(path.back(), value);
      }
      stateSaves.push_back(PendingStateSave{.owner = stash.owner, .table = std::move(saved)});
    } else {
      const toml::table* kept = m_stateStore.ownerTable(stash.owner);
      for (const auto& path : stash.paths) {
        if (path.empty()) {
          return false;
        }
        if (kept != nullptr) {
          restored = copyOverrideNode(*kept, next, path) || restored;
        }
      }
      for (const auto& [path, _] : stash.outside) {
        if (path.empty()) {
          return false;
        }
      }
      stateClears.push_back(stash.owner);
    }
  }

  const auto applyStateStashes = [&] {
    for (auto& save : stateSaves) {
      m_stateStore.setOwnerTable(save.owner, std::move(save.table));
    }
    for (const auto& owner : stateClears) {
      m_stateStore.clearOwner(owner);
    }
  };

  if (overrides.empty() && !anyCleared && !restored) {
    m_lastMutationError.clear();
    applyStateStashes();
    return true;
  }

  if (anyCleared) {
    reconcileCapsuleGroupOverrides(next);
  }

  if (!commitOverrideTable(std::move(next), changed)) {
    return false;
  }
  applyStateStashes();
  return true;
}

bool ConfigService::hasStash(std::string_view owner) const { return m_stateStore.ownerTable(owner) != nullptr; }

std::vector<std::pair<std::vector<std::string>, std::string>>
ConfigService::stashedOutside(const OverrideStash& stash) const {
  if (stash.op != OverrideStash::Op::Restore) {
    return {};
  }
  const toml::table* kept = m_stateStore.ownerTable(stash.owner);
  if (kept == nullptr) {
    return {};
  }
  std::vector<std::pair<std::vector<std::string>, std::string>> out;
  for (const auto& [path, _] : stash.outside) {
    if (path.empty()) {
      continue;
    }
    const toml::node* node = findOverrideNode(*kept, path);
    if (const auto* text = node != nullptr ? node->as_string() : nullptr) {
      out.emplace_back(path, text->get());
    }
  }
  return out;
}

bool ConfigService::commitOverrideTable(toml::table next, bool* changed, const OverrideDiagnostics& known) {
  if (next == m_overridesTable && !m_overridesUnwritten) {
    m_lastMutationError.clear();
    return true;
  }

  // writeOverridesToFile validates the new table and restores the persisted one on failure.
  m_overridesTable = std::move(next);
  if (!writeOverridesToFile(known)) {
    if (m_lastMutationError.empty()) {
      kLog.warn("failed to write {}", m_overridesPath);
    }
    return false;
  }
  if (changed != nullptr) {
    *changed = true;
  }
  loadAll();
  fireReloadCallbacks();
  return true;
}

std::optional<ConfigService::ThemeOverridesEdit> ConfigService::editThemeOverrides(
    const std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>>& sets,
    const std::vector<std::vector<std::string>>& clears
) {
  if (safe_layer::active()) {
    m_lastMutationError = i18n::tr("safe-mode.setting-is-off");
    return std::nullopt;
  }
  const std::filesystem::path path = noctalia::theme::themeOverridesPath();
  // Read again for each write: a hand edit since the last load is kept, and a file that does not parse is refused.
  auto text = noctalia::theme::readThemeOverridesText(path);
  if (!text) {
    m_lastMutationError = std::format("{}: {}", path.string(), text.error().message);
    return std::nullopt;
  }
  toml::table before;
  if (*text) {
    try {
      before = toml::parse(**text, path.string());
    } catch (const toml::parse_error& e) {
      m_lastMutationError = std::format("{}: {}", path.string(), e.description());
      return std::nullopt;
    }
  }

  toml::table next = before;
  for (const auto& clear : clears) {
    if (clear.size() < 2) {
      m_lastMutationError = "a theme-overrides path names a key";
      return std::nullopt;
    }
    std::vector<std::string> inFile = clear;
    inFile.front() = "values";
    eraseOverridePath(next, inFile);
  }
  for (const auto& [setPath, value] : sets) {
    if (setPath.size() < 2) {
      m_lastMutationError = "a theme-overrides path names a key";
      return std::nullopt;
    }
    toml::table* table = ensureTable(next, "values");
    for (std::size_t i = 1; table != nullptr && i + 1 < setPath.size(); ++i) {
      table = ensureTable(*table, setPath[i]);
    }
    if (table == nullptr) {
      m_lastMutationError = std::format("{}: {} is not a table", path.string(), setPath[setPath.size() - 2]);
      return std::nullopt;
    }
    insertOverrideValue(*table, setPath.back(), value);
  }
  if (next == before) {
    m_lastMutationError.clear();
    return ThemeOverridesEdit{.path = path};
  }

  std::ostringstream out;
  out << toml::toml_formatter{next, toml::toml_formatter::default_flags & ~toml::format_flags::allow_literal_strings};
  if (!out.good()) {
    m_lastMutationError = std::format("{}: cannot format the new table", path.string());
    return std::nullopt;
  }
  std::string nextText = out.str();

  // Refuse a value the theme loader would ignore: the write may add no theme report issue.
  const auto& vocabulary = noctalia::theme::shippedVocabulary();
  const auto issueKey = [](const noctalia::theme::ThemeIssue& issue) { return issue.key + ": " + issue.message; };
  std::set<std::string> known;
  if (auto old = noctalia::theme::parseThemeOverridesText(*text, vocabulary); old && *old) {
    for (const auto& issue : (*old)->issues) {
      known.insert(issueKey(issue));
    }
  }
  auto parsed = noctalia::theme::parseThemeOverridesText(nextText, vocabulary);
  if (!parsed) {
    m_lastMutationError = std::format("{}: {}", path.string(), parsed.error().message);
    return std::nullopt;
  }
  for (const auto& issue : (*parsed)->issues) {
    if (!known.contains(issueKey(issue))) {
      m_lastMutationError = std::format("{}: {}", path.string(), issueKey(issue));
      return std::nullopt;
    }
  }

  m_lastMutationError.clear();
  static const toml::table kNone;
  const auto* oldValues = before["values"].as_table();
  const auto* newValues = next["values"].as_table();
  return ThemeOverridesEdit{
      .path = path,
      .text = std::move(nextText),
      .changes = noctalia::config::changedValues(
          oldValues != nullptr ? *oldValues : kNone, newValues != nullptr ? *newValues : kNone, kThemeOverridesRoot
      ),
      .changed = true,
  };
}

void ConfigService::writeThemeOverrides(ThemeOverridesEdit edit) {
  noteChanges(std::move(edit.changes));
  writeTextFileAtomicAsync(
      edit.path, std::move(edit.text), std::nullopt,
      [this, alive = std::weak_ptr<int>(m_alive), path = edit.path](bool ok) {
        if (!ok && !alive.expired()) {
          notifySaveFailed(path);
          reloadAllSections(); // the tokens follow the file on disk again
        }
      }
  );
}

void ConfigService::loadThemeOverridesTable() {
  m_themeOverridesTable = toml::table{};
  const std::filesystem::path path = noctalia::theme::themeOverridesPath();
  auto text = noctalia::theme::readThemeOverridesText(path);
  m_themeOverridesText = text ? std::move(*text) : std::nullopt;
  if (!m_themeOverridesText) {
    return;
  }
  try {
    m_themeOverridesTable = toml::parse(*m_themeOverridesText, path.string());
  } catch (const toml::parse_error&) {
    // DesktopTheme reports the error and keeps its last good copy.
  }
}

std::vector<SettingChange> ConfigService::overrideChanges() const {
  // A bar, a monitor override or an idle behavior that only the overrides file holds comes and goes as one value: its
  // last key back at the default would leave an empty one behind.
  return changedValues(m_persistedOverridesTable, m_overridesTable, {}, [this](const std::vector<std::string>& path) {
    const auto named = [&path](std::initializer_list<std::string_view> table) {
      return path.size() == table.size() + 1
          && std::ranges::equal(table, path | std::views::take(table.size()), [](std::string_view want, const auto& is) {
               return want == "*" || want == is;
             });
    };
    if (named({"bar"})) {
      return !m_configFileBarNames.contains(path[1])
          && (m_persistedOverridesTable.at_path("bar")[path[1]].is_table()
              || !std::ranges::contains(m_config.bars, path[1], &BarConfig::name));
    }
    if (named({"bar", "*", "monitor"})) {
      const auto held = m_configFileMonitorOverrideNames.find(path[1]);
      return held == m_configFileMonitorOverrideNames.end() || !held->second.contains(path[3]);
    }
    if (named({"dock", "monitor"})) {
      return !m_configFileDockMonitorOverrideNames.contains(path[2]);
    }
    return named({"idle", "behavior"});
  });
}

void ConfigService::noteChanges(std::vector<SettingChange> changes) {
  if (m_journalPaused || changes.empty()) {
    return;
  }
  m_journal.record(std::move(changes), wallClockMs());
  saveChangeJournal();
}

void ConfigService::saveChangeJournal() { m_stateStore.setOwnerTable(kChangeJournalOwner, m_journal.toToml()); }

std::optional<ConfigService::CompositorWrites> ConfigService::undoChange(std::size_t index) {
  noctalia::config::ChangeJournal previous = m_journal;
  const auto writes = m_journal.undo(index, [this](const std::vector<std::string>& path) -> std::optional<std::string> {
    if (path.front() == kCompositorRoot || path.front() == kThemeOverridesRoot) {
      return std::nullopt; // in files of their own
    }
    const toml::node* node = findOverrideNode(m_overridesTable, path);
    return node != nullptr ? noctalia::config::storedValue(*node) : std::string{};
  });
  return applyJournal(writes, std::move(previous));
}

std::optional<ConfigService::CompositorWrites> ConfigService::redoChange() {
  noctalia::config::ChangeJournal previous = m_journal;
  const auto writes = m_journal.redo(wallClockMs());
  return applyJournal(writes, std::move(previous));
}

std::optional<ConfigService::CompositorWrites>
ConfigService::applyJournal(const std::vector<SettingChange>& writes, noctalia::config::ChangeJournal previous) {
  const JournalPause pause(*this);
  const auto refuse = [&](std::string error = {}) -> std::optional<CompositorWrites> {
    m_journal = std::move(previous);
    if (!error.empty()) {
      m_lastMutationError = std::move(error);
    }
    return std::nullopt;
  };
  if (m_overridesPath.empty() || overridesUnsettled()) {
    return refuse("the settings file is being saved");
  }

  CompositorWrites compositor;
  std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> themeSets;
  std::vector<std::vector<std::string>> themeClears;
  toml::table next = m_overridesTable;
  for (const auto& write : writes) {
    const auto stored = parseStoredValue(write.after);
    if (!stored && !write.after.empty()) {
      return refuse("a stored value cannot be read");
    }
    const toml::node* value = stored ? storedNode(*stored) : nullptr;
    if (write.path.size() == 2 && write.path[0] == kCompositorRoot) {
      compositor.emplace_back(write.path[1], value != nullptr ? value->value_or(std::string{}) : std::string{});
    } else if (write.path.front() == kThemeOverridesRoot) {
      if (value == nullptr) {
        themeClears.push_back(write.path);
      } else if (auto simple = simpleOverrideValue(*value)) {
        themeSets.emplace_back(write.path, std::move(*simple));
      } else {
        return refuse("a stored value cannot be read");
      }
    } else if (value == nullptr) {
      eraseOverridePath(next, write.path, overridePreserveDepthForPath(write.path));
    } else {
      toml::table* table = &next;
      for (std::size_t i = 0; table != nullptr && i + 1 < write.path.size(); ++i) {
        table = ensureTable(*table, write.path[i]);
      }
      if (table == nullptr) {
        return refuse("a stored value no longer fits");
      }
      value->visit([&](const auto& node) { table->insert_or_assign(write.path.back(), node); });
    }
  }

  std::optional<ThemeOverridesEdit> themeEdit;
  if (!themeSets.empty() || !themeClears.empty()) {
    themeEdit = editThemeOverrides(themeSets, themeClears);
    if (!themeEdit) {
      return refuse();
    }
  }
  if (!commitOverrideTable(std::move(next), nullptr)) {
    return refuse();
  }
  if (themeEdit && themeEdit->changed) {
    writeThemeOverrides(std::move(*themeEdit));
    loadAll();
    fireReloadCallbacks();
  }
  saveChangeJournal();
  return compositor;
}

bool ConfigService::clearOverride(const std::vector<std::string>& path) {
  bool changed = false;
  if (!clearOverrides({path}, &changed)) {
    return false;
  }
  return changed;
}

bool ConfigService::clearOverrides(const std::vector<std::vector<std::string>>& paths, bool* changed) {
  return mutateOverrides({}, paths, changed);
}

void ConfigService::moveLegacyCompositorSettings(
    const std::function<std::string(std::string_view key)>& value, std::string_view failure,
    const std::function<void(const std::string& key, const std::string& value)>& set
) {
  if (safe_layer::active()) {
    return; // the next normal start moves them
  }
  const JournalPause pause(*this);
  using Move = LegacyCompositorMove;
  for (LegacyCompositorSection& section : m_legacyCompositorSections) {
    const auto held = [&] {
      return std::ranges::all_of(section.sent, [&](const auto& sent) { return value(sent.first) == sent.second; });
    };
    const std::vector<std::string> path{"shell", std::string(section.name)};
    switch (section.move) {
    case Move::NotStarted:
      if (!hasOverride(path)) {
        section.move = Move::Finished;
        continue;
      }
      section.sent = section.settings(m_overridesTable);
      if (!held()) {
        for (const auto& [key, text] : section.sent) {
          set(key, text);
        }
        section.move = Move::Waiting;
        continue;
      }
      break;
    case Move::Waiting:
      if (!failure.empty()) {
        kLog.warn("compositor refused the [shell.{}] values ({}); kept them for the next start", section.name, failure);
        section.move = Move::Finished;
        continue;
      }
      if (!held()) {
        continue;
      }
      break;
    case Move::Finished:
      continue;
    }
    section.move = Move::Finished;
    (void)clearOverride(path);
  }
}

void ConfigService::moveLegacyThemeKeys() {
  if (safe_layer::active()) {
    return; // the next normal start moves them
  }
  const JournalPause pause(*this);
  const auto& vocabulary = noctalia::theme::shippedVocabulary();
  std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> sets;
  std::vector<std::vector<std::string>> clears;
  for (const auto& legacy : noctalia::config::kLegacyThemeKeys) {
    std::vector<std::string> oldPath{std::string(legacy.section), std::string(legacy.key)};
    const toml::node* node = findOverrideNode(m_overridesTable, oldPath);
    const auto key = vocabulary.keys.find(legacy.themeKey);
    if (node == nullptr || key == vocabulary.keys.end()) {
      continue;
    }
    clears.push_back(std::move(oldPath));
    std::vector<std::string> themePath{std::string(kThemeOverridesRoot), std::string(legacy.themeKey)};
    if (hasOverride(themePath)) {
      continue;
    }
    // A value of the wrong type for the theme key is only cleared, so it cannot block the other keys.
    using noctalia::theme::VocabularyType;
    const auto text = node->value_exact<std::string>();
    const auto number = node->value<double>();
    if (key->second.type == VocabularyType::Font && text) {
      const std::string trimmed = StringUtils::trim(*text);
      sets.emplace_back(std::move(themePath), trimmed.empty() ? std::string("system") : trimmed);
    } else if ((key->second.type == VocabularyType::Length || key->second.type == VocabularyType::Number) && !text
               && number && std::isfinite(*number)) {
      const double value = std::clamp(*number, key->second.min, key->second.max);
      sets.emplace_back(std::move(themePath), static_cast<std::int64_t>(std::lround(value)));
    }
  }
  if (!clears.empty() && !mutateOverrides(sets, clears, nullptr)) {
    kLog.warn("kept the old theme keys in {}: {}", m_overridesPath, m_lastMutationError);
  }
}

void ConfigService::moveLegacyCompositorThemeKeys(
    const std::function<std::string(std::string_view key)>& value,
    const std::function<bool(std::string_view key)>& customized,
    const std::function<void(const std::string& key, const std::string& value)>& set, std::string_view shellAccent
) {
  if (safe_layer::active()) {
    return; // the next normal start moves them
  }
  if (m_compositorThemeKeyMove == CompositorThemeKeyMove::Done) {
    return;
  }
  m_compositorThemeKeyMove = CompositorThemeKeyMove::Done;
  const JournalPause pause(*this);
  const auto& vocabulary = noctalia::theme::shippedVocabulary();
  // True when `number` is a built-in or current value of the key's tokens: the compositor's default, or a value an
  // earlier shell saved as if the user had chosen it.
  const auto tokenValue = [](const noctalia::theme::VocabularyKey& key, double number) {
    return std::ranges::any_of(key.tokens, [&](const std::string& token) {
      const auto& slots = Tokens::slots();
      const auto slot = std::ranges::find(slots, std::string_view(token), &Tokens::Slot::path);
      return slot != slots.end() && slot->kind == 'f'
          && (std::abs(slot->number - number) < 1.0e-4
              || std::abs(static_cast<double>(*static_cast<const float*>(slot->ptr)) - number) < 1.0e-4);
    });
  };
  std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> sets;
  std::vector<std::string> cleared;
  std::vector<std::string> configLines;
  for (const auto& legacy : noctalia::config::kLegacyCompositorThemeKeys) {
    const bool saved = customized(legacy.compositorKey);
    if (saved) {
      cleared.emplace_back(legacy.compositorKey);
    }
    const std::string text = value(legacy.compositorKey);
    double number = 0.0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), number);
    if (ec != std::errc{} || end != text.data() + text.size() || !std::isfinite(number)
        || (saved && std::ranges::contains(legacy.shellWritten, number))) {
      continue;
    }
    bool moved = false;
    for (const std::string_view themeKey : legacy.themeKeys) {
      std::vector<std::string> themePath{std::string(kThemeOverridesRoot), std::string(themeKey)};
      const auto it = vocabulary.keys.find(themeKey);
      if (it == vocabulary.keys.end() || hasOverride(themePath) || tokenValue(it->second, number)) {
        continue;
      }
      const double clamped = std::clamp(number, it->second.min, it->second.max);
      if (clamped != number) {
        kLog.info("{} {} is outside the range of \"{}\"; moved as {}", legacy.compositorKey, number, themeKey, clamped);
      }
      if (it->second.type == noctalia::theme::VocabularyType::Length) {
        sets.emplace_back(std::move(themePath), static_cast<std::int64_t>(std::lround(clamped)));
      } else {
        sets.emplace_back(std::move(themePath), clamped);
      }
      moved = true;
    }
    if (moved && !saved) {
      configLines.emplace_back(legacy.compositorKey);
    }
  }
  // The accent applied in both schemes, so it moves to both, and the source becomes custom unless it is the
  // wallpaper. A value equal to a theme accent or to the shell's published one came from an earlier shell: only
  // cleared.
  const std::string accentKey(noctalia::config::kLegacyCompositorAccentKey);
  const bool accentSaved = customized(accentKey);
  if (accentSaved) {
    cleared.push_back(accentKey);
  }
  const auto shellWritten = [shellAccent](const Color& color) {
    const std::string hex = formatRgbHex(color);
    if (Color published; tryParseHexColor(shellAccent, published) && formatRgbHex(published) == hex) {
      return true;
    }
    return std::ranges::any_of(Tokens::slots(), [&hex](const Tokens::Slot& slot) {
      return (slot.path == "scheme.dark.accent" || slot.path == "scheme.light.accent")
          && (formatRgbHex(rgbaHex(static_cast<std::uint32_t>(slot.number))) == hex
              || formatRgbHex(rgbaHex(*static_cast<const std::uint32_t*>(slot.ptr))) == hex);
    });
  };
  const std::vector<std::string> darkAccent{std::string(kThemeOverridesRoot), "dark", "accent"};
  const std::vector<std::string> lightAccent{std::string(kThemeOverridesRoot), "light", "accent"};
  if (Color accent; tryParseHexColor(value(accentKey), accent) && !shellWritten(accent) && !hasOverride(darkAccent)
                    && !hasOverride(lightAccent)) {
    const std::string hex = StringUtils::toLower(formatRgbHex(accent));
    sets.emplace_back(darkAccent, hex);
    sets.emplace_back(lightAccent, hex);
    if (m_config.theme.accentSource != AccentSource::Wallpaper) {
      sets.emplace_back(std::vector<std::string>{"theme", "accent_source"}, std::string("custom"));
    }
    if (!accentSaved) {
      configLines.push_back(accentKey);
    }
  }
  if (!sets.empty() && !mutateOverrides(sets, {}, nullptr)) {
    kLog.warn("kept the compositor's theme values: {}", m_lastMutationError);
    return;
  }
  for (const std::string& key : configLines) {
    kLog.warn("moved {} from the compositor config to theme-overrides.toml; remove it there, the theme value applies", key);
  }
  for (const std::string& key : cleared) {
    set(key, "");
  }
}

void ConfigService::seedScalesFromCompositor(
    const std::function<std::string(std::string_view key)>& value,
    const std::function<bool(std::string_view key)>& customized
) {
  if (safe_layer::active()) {
    return; // the next normal start moves them
  }
  const JournalPause pause(*this);
  if (m_scaleSeed == ScaleSeed::Done) {
    return;
  }
  m_scaleSeed = ScaleSeed::Done;
  std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> seeds;
  const auto seed = [&](bool set, std::string_view compositorKey, const noctalia::config::schema::Range<float>& range,
                        float current, std::vector<std::string> path) {
    if (set) {
      return;
    }
    const std::string text = value(compositorKey);
    float parsed = 0.0F;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), parsed);
    if (ec != std::errc{} || end != text.data() + text.size() || !std::isfinite(parsed)) {
      return;
    }
    if (parsed == 1.0F && !customized(compositorKey)) {
      return;
    }
    const float clamped = noctalia::config::schema::applyRange(parsed, range);
    if (std::abs(clamped - current) > 1.0e-4F) {
      seeds.emplace_back(std::move(path), static_cast<double>(clamped));
    }
  };
  seed(m_scaleKeysSet.uiScale, "appearance.ui_scale", noctalia::config::schema::kUiScaleRange, m_config.accessibility.uiScale,
       {"accessibility", "ui_scale"});
  seed(m_scaleKeysSet.cornerScale, "appearance.corner_scale", noctalia::config::schema::kCornerRadiusScaleRange,
       m_config.shell.cornerRadiusScale, {"shell", "corner_radius_scale"});
  if (!seeds.empty() && setOverrides(seeds)) {
    kLog.info("config: took {} scale value(s) from the compositor settings into the shell config", seeds.size());
  }
}

bool ConfigService::resetBarLaneOverride(const std::vector<std::string>& lanePath, bool* changed) {
  if (changed != nullptr) {
    *changed = false;
  }
  if (deferWhileOverridesUnsettled([this, lanePath] { resetBarLaneOverride(lanePath, nullptr); })) {
    return true;
  }
  if (m_overridesPath.empty() || !isBarLanePath(lanePath)) {
    return false;
  }

  toml::table next = m_overridesTable;
  bool anyChanged = eraseOverridePath(next, lanePath, overridePreserveDepthForPath(lanePath));

  // Restore the groups this lane holds. The scope's capsule_group array is shared with the other
  // lanes, so it is rewritten rather than cleared: only ids this lane references go back to their
  // config-file style, and GUI-created ones disappear with it.
  const std::vector<std::string> groupPath = capsuleGroupPathForBarLanePath(lanePath);
  if (findOverrideNode(next, groupPath) != nullptr) {
    toml::table baselineTable = next;
    eraseOverridePath(baselineTable, groupPath, overridePreserveDepthForPath(groupPath));
    const auto baseline = configForOverrides(baselineTable);
    if (!baseline.has_value()) {
      return false;
    }
    const std::vector<BarCapsuleGroupStyle>* baseGroups = barLaneCapsuleGroups(*baseline, lanePath);
    // Current state comes from the live config: `next` already dropped the lane override, so its
    // lane no longer names the groups that exist only because of it.
    const std::vector<BarCapsuleGroupStyle>* currentGroups = barLaneCapsuleGroups(m_config, lanePath);
    const std::vector<std::string>* baseLane = barLaneWidgets(*baseline, lanePath);
    const std::vector<std::string>* currentLane = barLaneWidgets(m_config, lanePath);
    if (baseGroups != nullptr && currentGroups != nullptr && baseLane != nullptr && currentLane != nullptr) {
      std::set<std::string> owned;
      collectLaneGroupIds(*baseLane, owned);
      collectLaneGroupIds(*currentLane, owned);

      std::vector<BarCapsuleGroupStyle> restored;
      restored.reserve(currentGroups->size());
      for (const auto& group : *currentGroups) {
        if (!owned.contains(group.id)) {
          restored.push_back(group);
          continue;
        }
        const auto it = std::ranges::find(*baseGroups, group.id, &BarCapsuleGroupStyle::id);
        if (it != baseGroups->end()) {
          restored.push_back(*it);
        }
      }
      for (const auto& group : *baseGroups) {
        if (owned.contains(group.id) && !std::ranges::contains(restored, group.id, &BarCapsuleGroupStyle::id)) {
          restored.push_back(group);
        }
      }

      if (restored != *currentGroups) {
        toml::table* scope = &next;
        for (std::size_t i = 0; i + 1 < groupPath.size() && scope != nullptr; ++i) {
          scope = scope->get_as<toml::table>(groupPath[i]);
        }
        if (scope != nullptr) {
          insertOverrideValue(*scope, groupPath.back(), restored);
          anyChanged = true;
        }
      }
    }
  }

  if (!anyChanged) {
    m_lastMutationError.clear();
    return true;
  }

  reconcileCapsuleGroupOverrides(next);
  return commitOverrideTable(std::move(next), changed);
}

bool ConfigService::renameOverrideTable(
    const std::vector<std::string>& oldPath, const std::vector<std::string>& newPath
) {
  if (deferWhileOverridesUnsettled([this, oldPath, newPath] { renameOverrideTable(oldPath, newPath); })) {
    return true;
  }
  if (m_overridesPath.empty() || oldPath.empty() || newPath.empty() || oldPath == newPath) {
    return false;
  }

  toml::table* oldParent = &m_overridesTable;
  for (std::size_t i = 0; i + 1 < oldPath.size(); ++i) {
    auto* next = oldParent->get_as<toml::table>(oldPath[i]);
    if (next == nullptr) {
      return false;
    }
    oldParent = next;
  }

  toml::node* oldNode = oldParent->get(oldPath.back());
  if (oldNode == nullptr || oldNode->as_table() == nullptr) {
    return false;
  }

  toml::table* newParent = &m_overridesTable;
  for (std::size_t i = 0; i + 1 < newPath.size(); ++i) {
    newParent = ensureTable(*newParent, newPath[i]);
    if (newParent == nullptr) {
      return false;
    }
  }

  if (newParent->get(newPath.back()) != nullptr) {
    return false;
  }

  if (oldParent == newParent) {
    std::vector<std::pair<std::string, const toml::node*>> entries;
    entries.reserve(oldParent->size());
    for (const auto& [key, node] : *oldParent) {
      std::string entryKey(key.str());
      if (entryKey == oldPath.back()) {
        entryKey = newPath.back();
      }
      entries.emplace_back(std::move(entryKey), &node);
    }

    toml::table renamed;
    for (const auto& [key, node] : entries) {
      renamed.insert_or_assign(key, *node);
    }
    *oldParent = std::move(renamed);
  } else {
    newParent->insert_or_assign(newPath.back(), *oldNode);
    oldParent->erase(oldPath.back());
    pruneEmptyOverrideTables(m_overridesTable, oldPath);
  }

  if (!writeOverridesToFile()) {
    kLog.warn("failed to write {}", m_overridesPath);
    return false;
  }
  loadAll();
  fireReloadCallbacks();
  return true;
}

bool ConfigService::hasConfiguredWallpaper() const {
  if (!m_defaultWallpaperPath.empty() || !m_lastWallpaperPath.empty()) {
    return true;
  }
  return !m_monitorWallpaperPaths.empty();
}

std::string ConfigService::firstRunWallpaperPath() const {
  if (m_setupMarkerPath.empty() || setupMarkerPresent()) {
    return {};
  }
  if (hasConfiguredWallpaper()) {
    return {};
  }
  const auto path = paths::assetPath("andromeda-wallpaper.png");
  std::error_code ec;
  if (!std::filesystem::exists(path, ec)) {
    return {};
  }
  return path.string();
}

std::string ConfigService::getWallpaperPath(const std::string& connectorName) const {
  if (const std::string bundled = firstRunWallpaperPath(); !bundled.empty()) {
    return bundled;
  }
  auto it = m_monitorWallpaperPaths.find(connectorName);
  if (it != m_monitorWallpaperPaths.end()) {
    return it->second;
  }
  return m_defaultWallpaperPath;
}

std::string ConfigService::getDefaultWallpaperPath() const {
  if (const std::string bundled = firstRunWallpaperPath(); !bundled.empty()) {
    return bundled;
  }
  return m_defaultWallpaperPath;
}

std::string ConfigService::getPaletteWallpaperPath() const {
  if (const std::string bundled = firstRunWallpaperPath(); !bundled.empty()) {
    return bundled;
  }
  if (!m_lastWallpaperPath.empty()) {
    return m_lastWallpaperPath;
  }
  return m_defaultWallpaperPath;
}

std::string ConfigService::getGreeterSyncWallpaperPath() const {
  std::string palettePath = getPaletteWallpaperPath();
  if (!palettePath.empty()) {
    return palettePath;
  }

  std::vector<std::string> connectors;
  connectors.reserve(m_monitorWallpaperPaths.size());
  for (const auto& [connector, path] : m_monitorWallpaperPaths) {
    if (!path.empty()) {
      connectors.push_back(connector);
    }
  }
  std::ranges::sort(connectors);
  for (const std::string& connector : connectors) {
    return m_monitorWallpaperPaths.at(connector);
  }
  return {};
}

void ConfigService::setWallpaperChangeCallback(ChangeCallback callback) {
  m_wallpaperChangeCallback = std::move(callback);
}

void ConfigService::setWallpaperPath(const std::optional<std::string>& connectorName, const std::string& path) {
  if (deferWhileOverridesUnsettled([this, connectorName, path] { setWallpaperPath(connectorName, path); })) {
    return;
  }
  if (m_overridesPath.empty()) {
    return;
  }

  bool changed = false;
  if (connectorName.has_value()) {
    auto it = m_monitorWallpaperPaths.find(*connectorName);
    if (it == m_monitorWallpaperPaths.end() || it->second != path) {
      m_monitorWallpaperPaths[*connectorName] = path;
      changed = true;
    }
  } else {
    if (m_defaultWallpaperPath != path) {
      m_defaultWallpaperPath = path;
      changed = true;
    }
  }

  // Track the most recently applied wallpaper so palette generation still has a usable image
  // when wallpaper management is only used on a subset of displays (no default path set).
  const bool lastChanged = (m_lastWallpaperPath != path);
  if (lastChanged) {
    m_lastWallpaperPath = path;
    changed = true;
  }

  if (!changed) {
    return;
  }

  // Mirror the change into the overrides table so writeOverridesToFile() serializes it.
  auto* wallpaperTbl = ensureTable(m_overridesTable, "wallpaper");
  if (connectorName.has_value()) {
    auto* monitorsTbl = ensureTable(*wallpaperTbl, "monitors");
    auto* monTbl = ensureTable(*monitorsTbl, *connectorName);
    monTbl->insert_or_assign("path", path);
  } else {
    auto* defaultTbl = ensureTable(*wallpaperTbl, "default");
    defaultTbl->insert_or_assign("path", path);
  }
  if (lastChanged) {
    auto* lastTbl = ensureTable(*wallpaperTbl, "last");
    lastTbl->insert_or_assign("path", path);
  }

  if (!writeOverridesToFile()) {
    kLog.warn("failed to write {}", m_overridesPath);
    return;
  }
  if (m_wallpaperBatchDepth > 0) {
    m_wallpaperBatchDirty = true;
    return;
  }
  if (m_wallpaperChangeCallback) {
    m_wallpaperChangeCallback();
  }
}

void ConfigService::extractWallpaperFromOverrides() { extractWallpaperFromTable(m_overridesTable); }

void ConfigService::extractWallpaperFromTable(const toml::table& table) {
  m_defaultWallpaperPath.clear();
  m_lastWallpaperPath.clear();
  m_monitorWallpaperPaths.clear();
  m_wallpaperFavorites.clear();

  if (const auto* wpDefault = table["wallpaper"]["default"].as_table()) {
    if (auto v = (*wpDefault)["path"].value<std::string>()) {
      m_defaultWallpaperPath = FileUtils::expandUserPath(*v).string();
    }
  }
  if (const auto* wpLast = table["wallpaper"]["last"].as_table()) {
    if (auto v = (*wpLast)["path"].value<std::string>()) {
      m_lastWallpaperPath = FileUtils::expandUserPath(*v).string();
    }
  }
  if (const auto* monitors = table["wallpaper"]["monitors"].as_table()) {
    for (const auto& [key, value] : *monitors) {
      if (const auto* monTbl = value.as_table()) {
        if (auto v = (*monTbl)["path"].value<std::string>()) {
          m_monitorWallpaperPaths[std::string(key.str())] = FileUtils::expandUserPath(*v).string();
        }
      }
    }
  }
  if (const auto* favorites = table["wallpaper"]["favorite"].as_array()) {
    for (const auto& node : *favorites) {
      const auto* favTbl = node.as_table();
      if (favTbl == nullptr) {
        continue;
      }
      WallpaperFavorite favorite;
      if (auto path = (*favTbl)["path"].value<std::string>()) {
        favorite.path = FileUtils::normalizeWallpaperPath(FileUtils::expandEnvVars(*path));
        favorite.configuredPath = *path;
      }
      if (favorite.path.empty()) {
        continue;
      }
      if (auto modeKey = (*favTbl)["theme_mode"].value<std::string>()) {
        if (auto parsed = enumFromKey(kThemeModes, *modeKey)) {
          favorite.themeMode = parsed;
        }
      }
      m_wallpaperFavorites.push_back(std::move(favorite));
    }
  }
}

void ConfigService::syncWallpaperFavoritesToOverridesTable() {
  auto* wallpaperTbl = ensureTable(m_overridesTable, "wallpaper");
  if (m_wallpaperFavorites.empty()) {
    wallpaperTbl->erase("favorite");
    return;
  }

  toml::array favoritesArray;
  favoritesArray.reserve(m_wallpaperFavorites.size());
  for (const auto& favorite : m_wallpaperFavorites) {
    toml::table entry;
    entry.insert("path", favorite.configuredPath.empty() ? favorite.path : favorite.configuredPath);
    if (favorite.themeMode.has_value()) {
      entry.insert("theme_mode", std::string(enumToKey(kThemeModes, *favorite.themeMode)));
    }
    favoritesArray.push_back(std::move(entry));
  }
  wallpaperTbl->insert_or_assign("favorite", std::move(favoritesArray));
}

const std::vector<WallpaperFavorite>& ConfigService::wallpaperFavorites() const noexcept {
  return m_wallpaperFavorites;
}

bool ConfigService::isWallpaperFavorite(std::string_view path) const {
  const std::string normalized = FileUtils::normalizeWallpaperPath(path);
  return std::ranges::any_of(m_wallpaperFavorites, [&](const auto& favorite) { return favorite.path == normalized; });
}

const WallpaperFavorite* ConfigService::wallpaperFavorite(std::string_view path) const {
  const std::string normalized = FileUtils::normalizeWallpaperPath(path);
  for (const auto& favorite : m_wallpaperFavorites) {
    if (favorite.path == normalized) {
      return &favorite;
    }
  }
  return nullptr;
}

void ConfigService::addWallpaperFavorite(std::string path, const std::optional<WallpaperFavorite>& preset) {
  if (deferWhileOverridesUnsettled([this, path, preset] { addWallpaperFavorite(path, preset); })) {
    return;
  }
  if (m_overridesPath.empty()) {
    return;
  }

  path = FileUtils::normalizeWallpaperPath(path);
  if (path.empty()) {
    return;
  }

  std::erase_if(m_wallpaperFavorites, [&](const WallpaperFavorite& favorite) { return favorite.path == path; });
  WallpaperFavorite favorite = preset.value_or(WallpaperFavorite{});
  favorite.path = std::move(path);
  m_wallpaperFavorites.push_back(std::move(favorite));

  syncWallpaperFavoritesToOverridesTable();
  if (!writeOverridesToFile()) {
    kLog.warn("failed to write {}", m_overridesPath);
    return;
  }}

void ConfigService::removeWallpaperFavorite(std::string_view path) {
  if (deferWhileOverridesUnsettled([this, path = std::string(path)] { removeWallpaperFavorite(path); })) {
    return;
  }
  if (m_overridesPath.empty()) {
    return;
  }

  const std::string normalized = FileUtils::normalizeWallpaperPath(path);
  const auto before = m_wallpaperFavorites.size();
  std::erase_if(m_wallpaperFavorites, [&](const WallpaperFavorite& favorite) { return favorite.path == normalized; });
  if (m_wallpaperFavorites.size() == before) {
    return;
  }

  syncWallpaperFavoritesToOverridesTable();
  if (!writeOverridesToFile()) {
    kLog.warn("failed to write {}", m_overridesPath);
    return;
  }}

void ConfigService::setWallpaperFavoriteThemeMode(std::string_view path, ThemeMode themeMode) {
  if (deferWhileOverridesUnsettled([this, path = std::string(path), themeMode] {
        setWallpaperFavoriteThemeMode(path, themeMode);
      })) {
    return;
  }
  if (m_overridesPath.empty()) {
    return;
  }

  const std::string normalized = FileUtils::normalizeWallpaperPath(path);
  bool changed = false;
  for (auto& favorite : m_wallpaperFavorites) {
    if (favorite.path != normalized) {
      continue;
    }
    if (favorite.themeMode != themeMode) {
      favorite.themeMode = themeMode;
      changed = true;
    }
    break;
  }
  if (!changed) {
    return;
  }

  syncWallpaperFavoritesToOverridesTable();
  if (!writeOverridesToFile()) {
    kLog.warn("failed to write {}", m_overridesPath);
    return;
  }}

void ConfigService::applyWallpaperSelection(
    const std::optional<std::string>& connectorName, const std::string& path, const WallpaperFavorite* applyTheme,
    const std::vector<std::string>& allConnectors
) {
  if (deferWhileOverridesUnsettled([this, connectorName, path,
                                    favorite = applyTheme != nullptr ? std::optional(*applyTheme) : std::nullopt,
                                    allConnectors] {
        applyWallpaperSelection(connectorName, path, favorite ? &*favorite : nullptr, allConnectors);
      })) {
    return;
  }
  if (m_overridesPath.empty()) {
    return;
  }

  bool changed = false;

  if (applyTheme != nullptr) {
    auto* themeTbl = ensureTable(m_overridesTable, "theme");
    if (applyTheme->themeMode.has_value() && m_config.theme.mode != *applyTheme->themeMode) {
      themeTbl->insert_or_assign("mode", std::string(enumToKey(kThemeModes, *applyTheme->themeMode)));
      changed = true;
    }
  }

  auto* wallpaperTbl = ensureTable(m_overridesTable, "wallpaper");

  if (connectorName.has_value() && !connectorName->empty()) {
    auto it = m_monitorWallpaperPaths.find(*connectorName);
    if (it == m_monitorWallpaperPaths.end() || it->second != path) {
      m_monitorWallpaperPaths[*connectorName] = path;
      changed = true;
    }
    auto* monitorsTbl = ensureTable(*wallpaperTbl, "monitors");
    auto* monTbl = ensureTable(*monitorsTbl, *connectorName);
    monTbl->insert_or_assign("path", path);
  } else {
    for (const auto& connector : allConnectors) {
      if (connector.empty()) {
        continue;
      }
      auto it = m_monitorWallpaperPaths.find(connector);
      if (it == m_monitorWallpaperPaths.end() || it->second != path) {
        m_monitorWallpaperPaths[connector] = path;
        changed = true;
      }
      auto* monitorsTbl = ensureTable(*wallpaperTbl, "monitors");
      auto* monTbl = ensureTable(*monitorsTbl, connector);
      monTbl->insert_or_assign("path", path);
    }
    if (m_defaultWallpaperPath != path) {
      m_defaultWallpaperPath = path;
      changed = true;
    }
    auto* defaultTbl = ensureTable(*wallpaperTbl, "default");
    defaultTbl->insert_or_assign("path", path);
  }

  if (m_lastWallpaperPath != path) {
    m_lastWallpaperPath = path;
    changed = true;
    auto* lastTbl = ensureTable(*wallpaperTbl, "last");
    lastTbl->insert_or_assign("path", path);
  }

  if (!changed) {
    return;
  }

  if (!writeOverridesToFile()) {
    kLog.warn("failed to write {}", m_overridesPath);
    return;
  }
  loadAll();
  fireReloadCallbacks();
  if (m_wallpaperChangeCallback) {
    m_wallpaperChangeCallback();
  }
}

bool ConfigService::writeOverridesToFile(const OverrideDiagnostics& known) {
  if (m_overridesPath.empty()) {
    m_overridesTable = m_persistedOverridesTable;
    return false;
  }
  if (!validateOverrideMutation(m_overridesTable, known)) {
    m_overridesTable = m_persistedOverridesTable;
    return false;
  }
  toml::table output = m_overridesTable;

  std::ostringstream out;
  out << toml::toml_formatter{output, toml::toml_formatter::default_flags & ~toml::format_flags::allow_literal_strings};
  if (!out.good()) {
    m_overridesTable = m_persistedOverridesTable;
    return false;
  }
  std::string text = out.str();
  writeTextFileAtomicAsync(
      m_overridesPath, text, std::nullopt,
      [this, alive = std::weak_ptr<int>(m_alive), path = m_overridesPath, text](bool ok) {
        if (!alive.expired()) {
          overridesWritten(path, text, ok);
        }
      }
  );
  noteChanges(overrideChanges());
  m_persistedOverridesTable = m_overridesTable;
  m_appliedOverridesContent = std::move(text);
  return true;
}

void ConfigService::overridesWritten(const std::filesystem::path& path, const std::string& text, bool ok) {
  m_overridesUnwritten = !ok;
  if (ok) {
    m_overridesOnDisk = text;
    return;
  }
  // What the file still holds is no outside edit: loading it would drop the change before a later save writes it.
  m_appliedOverridesContent = m_overridesOnDisk;
  notifySaveFailed(path);
}
