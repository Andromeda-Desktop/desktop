#include "bar/bar_widget_config.h"

#include "config/widget_config.h"
#include "core/files/resource_paths.h"
#include "tokens/island.h"
#include "ui/style.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>
#include <variant>

const WidgetSettingValue* WidgetConfig::findSetting(const std::string& key) const {
  const auto it = settings.find(key);
  return it != settings.end() ? &it->second : nullptr;
}

std::string WidgetConfig::getString(const std::string& key, const std::string& fallback) const {
  const auto* value = findSetting(key);
  const auto decoded = value != nullptr ? andromeda::config::widgetSettingValueAs<std::string>(*value) : std::nullopt;
  return decoded.value_or(fallback);
}

std::vector<std::string>
WidgetConfig::getStringList(const std::string& key, const std::vector<std::string>& fallback) const {
  const auto* value = findSetting(key);
  const auto decoded =
      value != nullptr ? andromeda::config::widgetSettingValueAs<std::vector<std::string>>(*value) : std::nullopt;
  return decoded.value_or(fallback);
}

std::int64_t WidgetConfig::getInt(const std::string& key, std::int64_t fallback) const {
  const auto* value = findSetting(key);
  const auto decoded = value != nullptr ? andromeda::config::widgetSettingValueAs<std::int64_t>(*value) : std::nullopt;
  return decoded.value_or(fallback);
}

double WidgetConfig::getDouble(const std::string& key, double fallback) const {
  const auto* value = findSetting(key);
  const auto decoded = value != nullptr ? andromeda::config::widgetSettingValueAs<double>(*value) : std::nullopt;
  return decoded.value_or(fallback);
}

bool WidgetConfig::getBool(const std::string& key, bool fallback) const {
  const auto* value = findSetting(key);
  const auto decoded = value != nullptr ? andromeda::config::widgetSettingValueAs<bool>(*value) : std::nullopt;
  return decoded.value_or(fallback);
}

ColorSpec
WidgetConfig::getColorSpec(const std::string& key, const ColorSpec& fallback, std::string_view context) const {
  const auto* value = findSetting(key);
  const auto decoded = value != nullptr
      ? andromeda::config::widgetSettingValueAs<ColorSpec>(*value, context.empty() ? std::string_view(key) : context)
      : std::nullopt;
  return decoded.value_or(fallback);
}

std::optional<ColorSpec> WidgetConfig::getOptionalColorSpec(const std::string& key, std::string_view context) const {
  const auto* value = findSetting(key);
  if (value == nullptr) {
    return std::nullopt;
  }
  if (const auto* v = std::get_if<std::string>(value)) {
    if (StringUtils::trim(*v).empty()) {
      return std::nullopt;
    }
  }
  return andromeda::config::widgetSettingValueAs<ColorSpec>(*value, context.empty() ? std::string_view(key) : context);
}

std::unordered_map<std::string, std::string>
WidgetConfig::getStringMap(const std::string& key, const std::unordered_map<std::string, std::string>& fallback) const {
  const auto it = tables.find(key);
  if (it == tables.end()) {
    return fallback;
  }
  return it->second;
}

bool WidgetConfig::hasSetting(const std::string& key) const { return findSetting(key) != nullptr; }

float resolveWidgetContentScale(float barScale, const WidgetConfig* widget, std::string_view context) {
  if (widget == nullptr) {
    return barScale;
  }

  const auto it = widget->settings.find("scale");
  if (it == widget->settings.end()) {
    return barScale;
  }

  double widgetScale = 1.0;
  if (const auto* rawDouble = std::get_if<double>(&it->second)) {
    if (!std::isfinite(*rawDouble)) {
      throw std::runtime_error(std::string(context) + ": expected finite number");
    }
    widgetScale = *rawDouble;
  } else if (const auto* rawInt = std::get_if<std::int64_t>(&it->second)) {
    widgetScale = static_cast<double>(*rawInt);
  } else {
    throw std::runtime_error(std::string(context) + ": expected finite number");
  }

  return barScale * std::clamp(static_cast<float>(widgetScale), 0.2F, 2.5F);
}

namespace {
  bool widgetConfigEqual(const WidgetConfig& a, const WidgetConfig& b) {
    return a.type == b.type && andromeda::config::storedSettingsEqual(a.settings, b.settings) && a.tables == b.tables;
  }

  toml::table widgetConfigTable(const WidgetConfig& widget) {
    toml::table table;
    if (!widget.type.empty()) {
      table.insert_or_assign("type", widget.type);
    }

    std::vector<std::string> keys;
    keys.reserve(widget.settings.size());
    for (const auto& [key, value] : widget.settings) {
      (void)value;
      keys.push_back(key);
    }
    std::ranges::sort(keys);

    for (const auto& key : keys) {
      andromeda::config::insertWidgetSettingValue(table, key, widget.settings.at(key));
    }
    std::vector<std::string> tableKeys;
    tableKeys.reserve(widget.tables.size());
    for (const auto& [key, map] : widget.tables) {
      (void)map;
      tableKeys.push_back(key);
    }
    std::ranges::sort(tableKeys);
    for (const auto& key : tableKeys) {
      const auto& map = widget.tables.at(key);
      toml::table subtable;
      std::vector<std::string> mapKeys;
      mapKeys.reserve(map.size());
      for (const auto& [mapKey, value] : map) {
        (void)value;
        mapKeys.push_back(mapKey);
      }
      std::ranges::sort(mapKeys);
      for (const auto& mapKey : mapKeys) {
        const auto& value = map.at(mapKey);
        subtable.insert_or_assign(mapKey, value);
      }
      table.insert_or_assign(key, std::move(subtable));
    }
    return table;
  }
} // namespace

bool barWidgetsEqual(const BarWidgets& a, const BarWidgets& b) {
  return a.byName.size() == b.byName.size() && std::ranges::all_of(a.byName, [&](const auto& entry) {
           const auto it = b.byName.find(entry.first);
           return it != b.byName.end() && widgetConfigEqual(entry.second, it->second);
         });
}

toml::table writeBarWidgets(const BarWidgets& widgets) {
  toml::table out;
  for (const auto& [name, widget] : widgets.byName) {
    out.insert_or_assign(name, widgetConfigTable(widget));
  }
  return out;
}

namespace andromeda::config {

  void seedBuiltinWidgets(BarWidgets& widgets) {
    auto seed = [&](const char* name, WidgetConfig wc) { widgets.byName.emplace(name, std::move(wc)); };

    WidgetConfig outputVolume;
    outputVolume.type = "volume";
    outputVolume.settings["device"] = std::string("output");
    seed("output_volume", std::move(outputVolume));

    WidgetConfig inputVolume;
    inputVolume.type = "volume";
    inputVolume.settings["device"] = std::string("input");
    seed("input_volume", std::move(inputVolume));

    WidgetConfig date;
    date.type = "clock";
    date.settings["display"] = std::string("date");
    seed("date", std::move(date));

    // Desktop Layouts v2, Windows: the Start button (layout-grid glyph) opens the launcher's apps grid in the 40 px
    // cell of the taskbar apps.
    WidgetConfig start;
    start.type = "launcher";
    start.settings["glyph"] = std::string("layout-grid");
    start.settings["icon_size"] = std::int64_t{20};
    start.settings["cell_size"] = std::int64_t{40};
    start.tables["actions"]["left"] = "panel-toggle launcher apps";
    seed("start", std::move(start));

    // Desktop Layouts, Windows: Task View next to Start opens the overview; the Start cell's size.
    WidgetConfig taskView;
    taskView.type = "launcher";
    taskView.settings["glyph"] = std::string("layout-board-split");
    taskView.settings["icon_size"] = std::int64_t{20};
    taskView.settings["cell_size"] = std::int64_t{40};
    taskView.tables["actions"]["left"] = "overview-toggle";
    seed("task_view", std::move(taskView));

    // Desktop Layouts, Windows: 24 px icons in 40 px cells over a running bar, window previews on hover.
    WidgetConfig windowsTaskbar;
    windowsTaskbar.type = "taskbar";
    windowsTaskbar.settings["icon_scale"] = 1.5;
    windowsTaskbar.settings["cell_size"] = std::int64_t{40};
    windowsTaskbar.settings["running_bar"] = true;
    windowsTaskbar.settings["window_previews"] = true;
    windowsTaskbar.settings["combine_apps"] = std::string("always");
    windowsTaskbar.settings["pinned_opacity"] = 1.0; // the running bar says what is open, not a faded icon
    seed("windows_taskbar", std::move(windowsTaskbar));

    // Desktop Layouts: Wi-Fi in the status cell is the symbol alone; the network name stays in its flyout.
    WidgetConfig statusNetwork;
    statusNetwork.type = "network";
    statusNetwork.settings["show_label"] = false;
    seed("status_network", std::move(statusNetwork));

    // Desktop Layouts: the volume in the status cell is the symbol alone, as on the boards.
    WidgetConfig statusVolume;
    statusVolume.type = "volume";
    statusVolume.settings["device"] = std::string("output");
    statusVolume.settings["show_label"] = false;
    seed("status_volume", std::move(statusVolume));

    // Desktop Layouts: the battery in the status cell is the symbol alone (boards desktop-layouts.html 1 and 7).
    WidgetConfig statusBattery;
    statusBattery.type = "battery";
    statusBattery.settings["display_mode"] = std::string("graphic");
    statusBattery.settings["show_label"] = false;
    seed("status_battery", std::move(statusBattery));

    // Desktop Layouts, Windows: time over date, right-aligned, in the taskbar's trailing group.
    WidgetConfig windowsClock;
    windowsClock.type = "clock";
    windowsClock.settings["format"] = std::string("{:%H:%M}\n{:%d/%m/%Y}");
    windowsClock.settings["stack_style"] = std::string("even");
    windowsClock.settings["follow_time_format"] = true;
    seed("windows_clock", std::move(windowsClock));

    // Desktop Layouts, macOS: the brand menu (session actions under the Andromeda mark), the bold app name, and the
    // one-line date and time.
    WidgetConfig brand;
    brand.type = "session";
    brand.settings["custom_image"] = paths::assetPath("amark.svg").string();
    brand.settings["custom_image_colorize"] = true;
    seed("brand", std::move(brand));

    // The Andromeda mark: a Control Center button with the brand image, for custom lanes.
    WidgetConfig andromedaMark;
    andromedaMark.type = "control-center";
    andromedaMark.settings["custom_image"] = paths::assetPath("amark.svg").string();
    andromedaMark.settings["custom_image_colorize"] = true;
    seed("andromeda_mark", std::move(andromedaMark));

    // Concept C islands: the launcher button starts the left island, the Control Center button ends the right one.
    WidgetConfig launcherButton;
    launcherButton.type = "launcher";
    launcherButton.settings["glyph"] = std::string("layout-grid");
    launcherButton.settings["cell_size"] = static_cast<std::int64_t>(Tokens::componentIslandCell);
    seed("launcher_button", std::move(launcherButton));

    // The Windows taskbar search pill: opens the launcher with its field focused.
    WidgetConfig searchPill;
    searchPill.type = "launcher";
    searchPill.settings["glyph"] = std::string("search");
    searchPill.settings["pill_width"] = static_cast<std::int64_t>(200);
    seed("search_pill", std::move(searchPill));

    WidgetConfig controlCenterButton;
    controlCenterButton.type = "control-center";
    controlCenterButton.settings["glyph"] = std::string(kControlCenterGlyph);
    seed("control_center_button", std::move(controlCenterButton));

    WidgetConfig macosApp;
    macosApp.type = "window_menu";
    seed("macos_app", std::move(macosApp));

    WidgetConfig macosClock;
    macosClock.type = "clock";
    macosClock.settings["format"] = std::string("{:%a %-d %b %H:%M}");
    macosClock.settings["follow_time_format"] = true;
    seed("macos_clock", std::move(macosClock));

    WidgetConfig activeWindow;
    activeWindow.type = "active_window";
    activeWindow.settings["max_length"] = 260.0;
    activeWindow.settings["min_length"] = 80.0;
    activeWindow.settings["icon_size"] = static_cast<double>(Style::fontSizeBody);
    activeWindow.settings["title_scroll"] = std::string("none");
    seed("active_window", std::move(activeWindow));

    WidgetConfig media;
    media.type = "media";
    media.settings["max_length"] = 220.0;
    media.settings["min_length"] = 80.0;
    media.settings["art_size"] = 16.0;
    media.settings["title_scroll"] = std::string("none");
    seed("media", std::move(media));

    WidgetConfig keyboardLayout;
    keyboardLayout.type = "keyboard_layout";
    keyboardLayout.settings["hide_when_single_layout"] = false;
    seed("keyboard_layout", std::move(keyboardLayout));

    // Every bar's language button: the short name alone, once there are two typing languages.
    WidgetConfig typingLanguage;
    typingLanguage.type = "keyboard_layout";
    typingLanguage.settings["hide_when_single_layout"] = true;
    typingLanguage.settings["show_glyph"] = false;
    seed("typing_language", std::move(typingLanguage));

    WidgetConfig lockKeys;
    lockKeys.type = "lock_keys";
    lockKeys.settings["show_caps_lock"] = true;
    lockKeys.settings["show_num_lock"] = true;
    lockKeys.settings["show_scroll_lock"] = false;
    lockKeys.settings["hide_when_off"] = false;
    lockKeys.settings["display"] = std::string("short");
    seed("lock_keys", std::move(lockKeys));

    WidgetConfig spacer;
    spacer.type = "spacer";
    spacer.settings["interactive"] = false;
    seed("spacer", std::move(spacer));
  }

  WidgetConfig readBarWidgetConfig(std::string_view widgetName, const toml::table& entryTable, const BarWidgets& base) {
    const std::string name(widgetName);
    WidgetConfig wc;

    if (auto type = entryTable["type"].value<std::string>()) {
      wc.type = *type;
      if (auto it = base.byName.find(name); it != base.byName.end() && it->second.type == wc.type) {
        wc.settings = it->second.settings;
        wc.tables = it->second.tables;
      }
    } else if (auto it = base.byName.find(name); it != base.byName.end()) {
      wc = it->second;
    } else {
      wc.type = name;
    }

    // Saved built-in clocks with a custom format predate this option. Don't let a new
    // preset default override their hour cycle unless the saved entry explicitly opts in.
    if (const auto follow = wc.settings.find("follow_time_format");
        wc.type == "clock" && follow != wc.settings.end() && entryTable.get("follow_time_format") == nullptr) {
      const auto overridesFormat = [&](const char* key) {
        const auto requested = entryTable[key].value<std::string>();
        if (!requested.has_value()) {
          return false;
        }
        const auto inherited = wc.settings.find(key);
        const auto* format = inherited == wc.settings.end() ? nullptr : std::get_if<std::string>(&inherited->second);
        return format == nullptr ? !requested->empty() : *requested != *format;
      };
      if (auto* enabled = std::get_if<bool>(&follow->second);
          enabled != nullptr && *enabled && (overridesFormat("format") || overridesFormat("vertical_format"))) {
        *enabled = false;
      }
    }

    for (const auto& [key, value] : entryTable) {
      if (key == "type") {
        continue;
      }
      if (const auto* tableValue = value.as_table()) {
        std::unordered_map<std::string, std::string> table;
        for (const auto& [tableKey, tableNode] : *tableValue) {
          if (auto parsed = tableNode.value<std::string>()) {
            table.emplace(std::string(tableKey.str()), *parsed);
          }
        }
        wc.tables[std::string(key.str())] = std::move(table);
      } else if (auto parsed = readWidgetSettingValue(value); parsed.has_value()) {
        wc.settings[std::string(key.str())] = std::move(*parsed);
      }
    }

    return wc;
  }

} // namespace andromeda::config
