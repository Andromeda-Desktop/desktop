#pragma once

#include "config/widget_setting_value.h"
#include "widgets/desktop_widget_settings_scope.h"
#include "widgets/setting_spec.h"

#include <string_view>
#include <unordered_map>
#include <vector>

namespace scripting {
  class PluginRegistry;
}

namespace desktop_settings {

  struct DesktopWidgetTypeSpec {
    std::string_view type;
    std::string_view labelKey;
    // Off for a type only the desktop's cards draw: the old editor cannot show one, so it does not add it.
    bool offered = true;
  };

  // One pickable widget type for the editor: built-in types (label translated)
  // plus every plugin [[desktop_widget]] entry (value = "author/plugin:entry").
  struct DesktopWidgetTypeOption {
    std::string value;
    std::string label;
  };

  [[nodiscard]] const std::vector<DesktopWidgetTypeSpec>& desktopWidgetTypeSpecs();
  [[nodiscard]] std::vector<DesktopWidgetTypeOption> desktopWidgetTypeOptions();
  [[nodiscard]] std::string desktopWidgetTypeLabel(std::string_view type);
  [[nodiscard]] std::vector<settings::WidgetSettingSpec> desktopWidgetSettingSpecs(std::string_view type);
  [[nodiscard]] std::vector<settings::WidgetSettingSpec> commonDesktopWidgetSettingSpecs(std::string_view type = {});
  // Schema projection (per-type + common settings), consumed by `config validate`.
  [[nodiscard]] andromeda::config::schema::WidgetSettingSchema
  desktopWidgetSettingSchema(std::string_view type, scripting::PluginRegistry* pluginRegistry = nullptr);
  void applyDesktopWidgetDefaultSettings(
      std::unordered_map<std::string, WidgetSettingValue>& settings, std::string_view type,
      DesktopWidgetSettingsScope scope
  );
  void applyAllDesktopWidgetDefaultSettings(
      std::unordered_map<std::string, WidgetSettingValue>& settings, std::string_view type
  );

} // namespace desktop_settings
