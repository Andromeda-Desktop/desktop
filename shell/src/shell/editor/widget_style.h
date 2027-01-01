#pragma once

#include "config/widget_setting_value.h"
#include "widgets/setting_spec.h"

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

struct Config;
struct GridWidgetState;

// Which settings of a widget its panel in either editor offers.
namespace desktop_edit {

  using WidgetSettings = std::unordered_map<std::string, WidgetSettingValue>;

  // The settings the desktop draws a widget of this type with, top to bottom; empty when it has none. The old editor's
  // others, such as the font of a widget that is a card now, change nothing here and are left out.
  [[nodiscard]] std::vector<settings::WidgetSettingSpec>
  styleSpecs(std::string_view type, const WidgetSettings& settings, const Config& config);

  // Of a widget that is there: its shape decides too.
  [[nodiscard]] std::vector<settings::WidgetSettingSpec> styleSpecs(const GridWidgetState& widget, const Config& config);

  // Of a widget on the lock screen: a private one is asked first whether a locked screen may show it.
  [[nodiscard]] std::vector<settings::WidgetSettingSpec>
  lockStyleSpecs(const GridWidgetState& widget, const Config& config);

  // `settings` with `key` set to `value`, and with what that makes void taken out.
  [[nodiscard]] WidgetSettings
  withSetting(std::string_view type, WidgetSettings settings, const std::string& key, WidgetSettingValue value);

} // namespace desktop_edit
