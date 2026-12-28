#pragma once

#include "config/color_spec.h"
#include "config/widget_setting_value.h"
#include "protocols/toml.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// [widget.<name>]: the bar widgets, their built-in set and what the file says of them.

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

[[nodiscard]] float
resolveWidgetContentScale(float barScale, const WidgetConfig* widget, std::string_view context = "widget.scale");

// Every bar widget by name. A reference into it ends at the next reload or write.
struct BarWidgets {
  std::unordered_map<std::string, WidgetConfig> byName;
};

// Compares numbers by value: 1 and 1.0 are the same setting.
[[nodiscard]] bool barWidgetsEqual(const BarWidgets& a, const BarWidgets& b);
// The [widget] table.
[[nodiscard]] toml::table writeBarWidgets(const BarWidgets& widgets);

namespace andromeda::config {

  // The Control Center button in the bar of every layout, and setup, which shows new users what to press.
  inline constexpr const char* kControlCenterGlyph = "adjustments-horizontal";

  void seedBuiltinWidgets(BarWidgets& widgets);

  // Resolves one `[widget.<name>]` table against the widgets read before it. This is the canonical bar-widget instance
  // resolution used by runtime loading and `config validate`.
  [[nodiscard]] WidgetConfig
  readBarWidgetConfig(std::string_view widgetName, const toml::table& entryTable, const BarWidgets& base);

} // namespace andromeda::config
