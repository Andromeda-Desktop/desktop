#pragma once

#include "config/widget_setting_value.h"
#include "shell/settings/widget_settings_registry.h"

#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

struct Config;

// Which settings of a desktop widget its panel in edit mode offers.
namespace desktop_edit {

  using WidgetSettings = std::unordered_map<std::string, WidgetSettingValue>;

  // The settings the desktop draws a widget of this type with, top to bottom; empty when it has none. The old editor's
  // others, such as the font of a widget that is a card now, change nothing here and are left out.
  [[nodiscard]] std::vector<settings::WidgetSettingSpec>
  styleSpecs(std::string_view type, const WidgetSettings& settings, const Config& config);

  // `settings` with `key` set to `value`, and with what that makes void taken out.
  [[nodiscard]] WidgetSettings
  withSetting(std::string_view type, WidgetSettings settings, const std::string& key, WidgetSettingValue value);

  // The value nearest to `wanted`, by whole steps from `now`, that `hasRoom`; `now` when no further one has.
  [[nodiscard]] double
  nearestWithRoom(double now, double wanted, double step, const std::function<bool(double)>& hasRoom);

} // namespace desktop_edit
