#pragma once

#include "config/widget_setting_value.h"
#include "shell/settings/widget_settings_registry.h"

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

class Flex;

// The rows a widget's settings are changed with, one per setting spec: its label and the control of its kind.
namespace desktop_settings {

  using WidgetSettings = std::unordered_map<std::string, WidgetSettingValue>;

  struct SettingRowContext {
    // The ui scale the row is built for.
    float scale = 1.0F;
    float rowHeight = 0.0F;
    // How a row's label and control share its width.
    float labelGrow = 1.0F;
    float controlGrow = 1.0F;
    // A new value, also while a slider moves. Returns the number the setting holds when it is not `value`.
    std::function<std::optional<double>(const std::string& key, WidgetSettingValue value)> change;
    // The end of a run of changes: a slider let go, a field left, a choice made. May be empty.
    std::function<void(const std::string& key)> settle;
  };

  // Whether the values of the other settings show this one.
  [[nodiscard]] bool settingRowShows(
      const settings::WidgetSettingSpec& spec, const WidgetSettings& settings,
      const std::vector<settings::WidgetSettingSpec>& allSpecs
  );
  [[nodiscard]] bool
  anySettingRowShows(const std::vector<settings::WidgetSettingSpec>& specs, const WidgetSettings& settings);
  // Whether the value of `key` decides if one of the rows shows.
  [[nodiscard]] bool settingRowsDependOn(const std::vector<settings::WidgetSettingSpec>& specs, std::string_view key);
  // Appends a row for every spec that shows now.
  void addSettingRows(
      Flex& content, const std::vector<settings::WidgetSettingSpec>& specs, const WidgetSettings& settings,
      const SettingRowContext& context
  );

} // namespace desktop_settings
