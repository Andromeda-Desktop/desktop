#pragma once

#include "config/widget_setting_value.h"
#include "protocols/toml.h"

#include <optional>
#include <string_view>

namespace andromeda::config {

  [[nodiscard]] std::optional<WidgetSettingValue> readWidgetSettingValue(const toml::node& node);

  void insertWidgetSettingValue(toml::table& table, std::string_view key, const WidgetSettingValue& value);

} // namespace andromeda::config
