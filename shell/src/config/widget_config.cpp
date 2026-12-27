#include "config/widget_config.h"

#include "core/files/resource_paths.h"

#include "ui/style.h"

#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace andromeda::config {

  std::optional<WidgetSettingValue> readWidgetSettingValue(const toml::node& node) {
    if (const auto* stringValue = node.as_string()) {
      return WidgetSettingValue{stringValue->get()};
    }
    if (const auto* intValue = node.as_integer()) {
      return WidgetSettingValue{intValue->get()};
    }
    if (const auto* floatValue = node.as_floating_point()) {
      return WidgetSettingValue{floatValue->get()};
    }
    if (const auto* boolValue = node.as_boolean()) {
      return WidgetSettingValue{boolValue->get()};
    }
    if (const auto* arrayValue = node.as_array()) {
      std::vector<std::string> strings;
      for (const auto& item : *arrayValue) {
        if (auto value = item.value<std::string>()) {
          strings.push_back(*value);
        }
      }
      // GCC 16+: -Wfree-nonheap-object false positive on variant move-return.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wfree-nonheap-object"
      return WidgetSettingValue{std::move(strings)};
#pragma GCC diagnostic pop
    }
    if (const auto* tableValue = node.as_table()) {
      WidgetSettingStringMap strings;
      for (const auto& [key, valueNode] : *tableValue) {
        const auto value = valueNode.value<std::string>();
        if (!value.has_value()) {
          return std::nullopt;
        }
        strings.emplace(std::string(key.str()), *value);
      }
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wfree-nonheap-object"
      return WidgetSettingValue{std::move(strings)};
#pragma GCC diagnostic pop
    }
    return std::nullopt;
  }

  void seedBuiltinWidgets(Config& config) {
    auto seed = [&](const char* name, WidgetConfig wc) { config.widgets.emplace(name, std::move(wc)); };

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

  void seedTaskbarPins(Config& config) {
    const auto taskbar = config.widgets.find("windows_taskbar");
    if (taskbar != config.widgets.end() && !taskbar->second.hasSetting("pinned")) {
      taskbar->second.settings["pinned"] = config.dock.pinned;
    }
  }

  WidgetConfig
  readBarWidgetConfig(std::string_view widgetName, const toml::table& entryTable, const Config& baseConfig) {
    const std::string name(widgetName);
    WidgetConfig wc;

    if (auto type = entryTable["type"].value<std::string>()) {
      wc.type = *type;
      if (auto it = baseConfig.widgets.find(name); it != baseConfig.widgets.end() && it->second.type == wc.type) {
        wc.settings = it->second.settings;
        wc.tables = it->second.tables;
      }
    } else if (auto it = baseConfig.widgets.find(name); it != baseConfig.widgets.end()) {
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
