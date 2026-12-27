#pragma once

#include "config/config_types.h"
#include "protocols/toml.h"

#include <optional>
#include <string_view>

namespace andromeda::config {

  // The Control Center button in the bar of every layout, and setup, which shows new users what to press.
  inline constexpr const char* kControlCenterGlyph = "adjustments-horizontal";

  void seedBuiltinWidgets(Config& config);

  // The Windows taskbar takes the dock's place, so it starts with the dock's apps until it has a list of its own, an
  // empty one included. Runs once the dock is read.
  void seedTaskbarPins(Config& config);

  [[nodiscard]] std::optional<WidgetSettingValue> readWidgetSettingValue(const toml::node& node);

  // Resolves one `[widget.<name>]` table against the config parsed so far. This
  // is the canonical bar-widget instance resolution used by runtime loading and
  // `config validate`.
  [[nodiscard]] WidgetConfig
  readBarWidgetConfig(std::string_view widgetName, const toml::table& entryTable, const Config& baseConfig);

} // namespace andromeda::config
