#include "bar/bar_settings.h"
#include "bar/bar_widget_config.h"
#include "config/feature_settings.h"
#include "config/widget_config.h"
#include "dock/dock_settings.h"
#include "protocols/toml.h"
#include "tests/test_main.h"

#include <print>
#include <string>
#include <variant>

namespace {

  bool expect(bool condition, const char* message) {
    if (!condition) {
      std::println(stderr, "config_widget_test: FAIL: {}", message);
      return false;
    }
    return true;
  }

  bool expectStringSetting(const WidgetConfig& widget, const std::string& key, const std::string& expected) {
    const auto it = widget.settings.find(key);
    if (it == widget.settings.end()) {
      std::println(stderr, "config_widget_test: FAIL: missing setting '{}'", key);
      return false;
    }
    const auto* actual = std::get_if<std::string>(&it->second);
    if (actual == nullptr || *actual != expected) {
      std::println(stderr, "config_widget_test: FAIL: setting '{}': expected '{}'", key, expected);
      return false;
    }
    return true;
  }

  bool expectBoolSetting(const WidgetConfig& widget, const std::string& key, bool expected) {
    const auto it = widget.settings.find(key);
    if (it == widget.settings.end()) {
      std::println(stderr, "config_widget_test: FAIL: missing setting '{}'", key);
      return false;
    }
    const auto* actual = std::get_if<bool>(&it->second);
    if (actual == nullptr || *actual != expected) {
      std::println(stderr, "config_widget_test: FAIL: setting '{}': expected {}", key, expected);
      return false;
    }
    return true;
  }

  bool expectStringMapEntry(
      const WidgetConfig& widget, const std::string& tableKey, const std::string& key, const std::string& expected
  ) {
    const auto tableIt = widget.tables.find(tableKey);
    if (tableIt == widget.tables.end()) {
      std::println(stderr, "config_widget_test: FAIL: missing table '{}'", tableKey);
      return false;
    }
    const auto valueIt = tableIt->second.find(key);
    if (valueIt == tableIt->second.end() || valueIt->second != expected) {
      std::println(stderr, "config_widget_test: FAIL: table '{}.{}': expected '{}'", tableKey, key, expected);
      return false;
    }
    return true;
  }

} // namespace

TEST_MAIN(config_widget) {
  bool ok = true;

  BarWidgets base;
  andromeda::config::seedBuiltinWidgets(base);

  const auto parsed = toml::parse("[widget.output_volume]\nshow_label = false\n");
  const auto* widgetRoot = parsed["widget"].as_table();
  const auto* tempTable = widgetRoot != nullptr ? (*widgetRoot)["output_volume"].as_table() : nullptr;
  if (!expect(tempTable != nullptr, "parsed widget.output_volume table")) {
    return 1;
  }

  const WidgetConfig temp = andromeda::config::readBarWidgetConfig("output_volume", *tempTable, base);
  ok = expect(temp.type == "volume", "output_volume resolves to volume") && ok;
  ok = expectStringSetting(temp, "device", "output") && ok;
  ok = expectBoolSetting(temp, "show_label", false) && ok;

  const auto customParsed = toml::parse("[widget.my_clock]\nformat = \"{:%H:%M}\"\n");
  const auto* customRoot = customParsed["widget"].as_table();
  const auto* customTable = customRoot != nullptr ? (*customRoot)["my_clock"].as_table() : nullptr;
  if (!expect(customTable != nullptr, "parsed widget.my_clock table")) {
    return 1;
  }

  const WidgetConfig custom = andromeda::config::readBarWidgetConfig("my_clock", *customTable, base);
  ok = expect(custom.type == "my_clock", "unknown widget name resolves to its own type") && ok;
  ok = expectStringSetting(custom, "format", "{:%H:%M}") && ok;

  for (const char* name : {"macos_clock", "windows_clock"}) {
    const auto resolve = [&](const toml::table& entry) {
      return andromeda::config::readBarWidgetConfig(name, entry, base);
    };
    toml::table stock;
    stock.insert_or_assign("format", std::get<std::string>(base.byName.at(name).settings.at("format")));
    ok = expectBoolSetting(resolve(stock), "follow_time_format", true) && ok;
    ok = expectBoolSetting(resolve(toml::parse("show_label = false\n")), "follow_time_format", true) && ok;
    const auto saved = resolve(toml::parse("type = 'clock'\nformat = '{:%H:%M:%S}'\n"));
    ok = expectStringSetting(saved, "format", "{:%H:%M:%S}") && ok;
    ok = expectBoolSetting(saved, "follow_time_format", false) && ok;
    ok = expectBoolSetting(resolve(toml::parse("vertical_format = '{:%H}'\n")), "follow_time_format", false) && ok;
    ok = expectBoolSetting(resolve(toml::parse("vertical_format = ''\n")), "follow_time_format", true) && ok;
    const auto optedIn = resolve(toml::parse("format = '{:%H:%M:%S}'\nfollow_time_format = true\n"));
    ok = expectBoolSetting(optedIn, "follow_time_format", true) && ok;
    const auto optedOut = resolve(toml::parse("follow_time_format = false\n"));
    ok = expectBoolSetting(optedOut, "follow_time_format", false) && ok;
  }

  const auto layoutParsed = toml::parse(
      "[widget.keyboard_layout]\n"
      "show_label = true\n"
      "[widget.keyboard_layout.custom_labels]\n"
      "\"English (US)\" = \"EN\"\n"
  );
  const auto* layoutRoot = layoutParsed["widget"].as_table();
  const auto* layoutTable = layoutRoot != nullptr ? (*layoutRoot)["keyboard_layout"].as_table() : nullptr;
  if (!expect(layoutTable != nullptr, "parsed widget.keyboard_layout table")) {
    return 1;
  }

  const WidgetConfig layout = andromeda::config::readBarWidgetConfig("keyboard_layout", *layoutTable, base);
  ok = expect(layout.type == "keyboard_layout", "keyboard_layout keeps builtin type") && ok;
  ok = expectBoolSetting(layout, "hide_when_single_layout", false) && ok;
  ok = expectStringMapEntry(layout, "custom_labels", "English (US)", "EN") && ok;

  const auto mapValueParsed = toml::parse("[output_glyphs]\n\"eDP-1\" = \"laptop\"\n\"DP-1\" = \"monitor\"\n");
  const auto* mapValueNode = mapValueParsed.get("output_glyphs");
  if (!expect(mapValueNode != nullptr, "parsed string-map widget setting")) {
    return 1;
  }
  const auto mapValue = andromeda::config::readWidgetSettingValue(*mapValueNode);
  ok = expect(mapValue.has_value(), "string-map widget setting parses") && ok;
  if (mapValue.has_value()) {
    const auto* values = std::get_if<WidgetSettingStringMap>(&*mapValue);
    ok = expect(values != nullptr, "string-map widget setting has map type") && ok;
    if (values != nullptr) {
      ok = expect(values->size() == 2, "string-map widget setting size") && ok;
      ok = expect(values->at("eDP-1") == "laptop", "string-map widget setting first value") && ok;
      ok = expect(values->at("DP-1") == "monitor", "string-map widget setting second value") && ok;
    }
  }

  const auto invalidMapValueParsed = toml::parse("[output_glyphs]\n\"eDP-1\" = 1\n");
  const auto* invalidMapValueNode = invalidMapValueParsed.get("output_glyphs");
  if (!expect(invalidMapValueNode != nullptr, "parsed invalid string-map widget setting")) {
    return 1;
  }
  ok = expect(
           !andromeda::config::readWidgetSettingValue(*invalidMapValueNode).has_value(),
           "string-map widget setting rejects non-string values"
       )
      && ok;

  BarConfig bar;
  bar.widgetCapsuleRadius = 12.0;
  WidgetConfig workspaces;
  workspaces.type = "workspaces";
  workspaces.settings["capsule"] = true;
  workspaces.settings["capsule_radius"] = std::string("auto");
  const WidgetBarCapsuleSpec automaticCapsule = resolveWidgetBarCapsuleSpec(bar, &workspaces);
  ok = expect(automaticCapsule.enabled, "workspaces capsule is enabled with an automatic radius") && ok;
  ok = expect(
           automaticCapsule.radius.has_value() && *automaticCapsule.radius == 12.0F,
           "automatic widget capsule radius keeps the bar radius"
       )
      && ok;

  workspaces.settings["capsule_radius"] = 7.0;
  const WidgetBarCapsuleSpec explicitCapsule = resolveWidgetBarCapsuleSpec(bar, &workspaces);
  ok = expect(
           explicitCapsule.radius.has_value() && *explicitCapsule.radius == 7.0F,
           "numeric widget capsule radius overrides the bar radius"
       )
      && ok;
  ok = expect(explicitCapsule.borderWidth == Style::borderWidth, "widget capsule uses default border width") && ok;

  WidgetConfig launcher;
  launcher.type = "launcher";
  launcher.settings["capsule"] = true;
  launcher.settings["capsule_radius"] = 7.0;
  const WidgetBarCapsuleSpec barRadiusCapsule = resolveWidgetBarCapsuleSpec(bar, &launcher);
  ok = expect(
           barRadiusCapsule.radius.has_value() && *barRadiusCapsule.radius == 12.0F,
           "only the taskbar and workspaces read their own capsule radius"
       )
      && ok;

  BarCapsuleGroupStyle group;
  group.id = "g1";
  group.borderSpecified = true;
  group.border = colorSpecFromRole(ColorRole::Stroke);
  group.borderWidth = 2.5F;
  const WidgetBarCapsuleSpec groupSpec = capsuleSpecFromGroup(bar, group);
  ok = expect(groupSpec.borderWidth == 2.5F, "capsule group border width reaches the resolved spec") && ok;

  // The Windows taskbar starts with the dock's apps and keeps a list of its own, an empty one included.
  const auto taskbarPins = [](const char* own, std::vector<std::string> dock) {
    Config config;
    auto& widgets = config.features.get<BarWidgets>();
    if (!dock.empty()) {
      config.features.get<DockSettings>().pinned = std::move(dock);
    }
    if (own != nullptr) {
      const auto table = toml::parse(own);
      widgets.byName["windows_taskbar"] = andromeda::config::readBarWidgetConfig("windows_taskbar", table, widgets);
    }
    andromeda::config::amendForFeatures(config);
    return widgets.byName["windows_taskbar"].getStringList("pinned", {"no list"});
  };
  using Apps = std::vector<std::string>;
  ok = expect(taskbarPins(nullptr, {}) == DockSettings{}.pinned, "the first Windows taskbar has the dock's apps") && ok;
  ok = expect(taskbarPins("icon_scale = 1.0", {"org.example.Mail"}) == Apps{"org.example.Mail"}, "it follows the dock") && ok;
  ok = expect(taskbarPins("pinned = [\"a\"]", {}) == Apps{"a"}, "a list of its own stays") && ok;
  ok = expect(taskbarPins("pinned = []", {}).empty(), "a taskbar the user emptied stays empty") && ok;

  return ok ? 0 : 1;
}
