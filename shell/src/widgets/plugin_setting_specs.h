#pragma once

#include "config/feature_settings.h"
#include "widgets/setting_spec.h"

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace scripting {
  struct ManifestField;
  struct PluginEntry;
  class PluginTranslationCatalog;
} // namespace scripting

// The settings a plugin declares in its manifest, and [plugin_settings], which holds their values.
namespace settings {

  // [plugin_settings."author/plugin"]: open-ended per-plugin values, validated against each plugin's manifest. Keys may
  // contain '/', so this is a root table of its own. A reference into it ends at the next reload or write.
  struct PluginSettings {
    std::unordered_map<std::string, std::unordered_map<std::string, WidgetSettingValue>> byPlugin;
  };

  // Build settings specs from a plugin entry's declared setting schema.
  [[nodiscard]] std::vector<WidgetSettingSpec> manifestSettingSpecs(
      const std::vector<scripting::ManifestField>& fields,
      const scripting::PluginTranslationCatalog* translations = nullptr
  );
  [[nodiscard]] std::vector<WidgetSettingSpec> pluginPanelShellSettingSpecs(const scripting::PluginEntry& entry);

  // Effectiveness of a [plugin_settings."author/plugin"] override: absent values
  // resolve to the manifest-declared default, so an override equal to the plugin
  // default is not "effective".
  [[nodiscard]] bool pluginSettingOverrideIsEffective(
      std::string_view pluginId, std::string_view settingKey, const Config& withOverride, const Config& withoutOverride
  );

  [[nodiscard]] const andromeda::config::FeatureSettings& pluginSettingsFeature();

} // namespace settings
