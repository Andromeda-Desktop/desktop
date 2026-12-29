#pragma once

#include "bar/bar_widget_config.h"
#include "config/config_types.h"
#include "config/schema/widget_schema.h"
#include "widgets/setting_spec.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace scripting {
  class PluginRegistry;
} // namespace scripting

namespace settings {

  enum class WidgetReferenceKind : std::uint8_t {
    BuiltIn,
    Named,
    Unknown,
    Plugin, // a plugin [[widget]] entry from the plugin registry
  };

  struct WidgetTypeSpec {
    std::string_view type;
    std::string_view labelKey;
    std::string_view glyph;
    bool supportsMultipleInstances = true;
    bool visibleInPicker = true;
  };

  struct WidgetReferenceInfo {
    std::string title;
    std::string detail;
    WidgetReferenceKind kind = WidgetReferenceKind::Unknown;
  };

  struct WidgetPickerEntry {
    std::string value; // for Plugin entries this is the entry id "author/plugin:entry"
    std::string label;
    std::string description;
    std::string icon;
    WidgetReferenceKind kind = WidgetReferenceKind::Unknown;
  };

  [[nodiscard]] const std::vector<WidgetTypeSpec>& widgetTypeSpecs();
  [[nodiscard]] bool isBuiltInWidgetType(std::string_view type);
  // Whether `type` names a plugin [[widget]] entry ("author/plugin:entry").
  [[nodiscard]] bool isPluginWidgetType(std::string_view type);
  [[nodiscard]] bool widgetTypeRequiresNamedConfig(std::string_view type);
  [[nodiscard]] std::string widgetTypeForReference(const Config& cfg, std::string_view name);
  // A break or a line of the bar, or the room of its clock: it has a place and no settings.
  [[nodiscard]] bool isLanePiece(std::string_view name);
  // False for a setting that an island_* widget fixes itself: its symbol alone, its percent alone.
  [[nodiscard]] bool widgetTakesSetting(std::string_view name, std::string_view key);
  [[nodiscard]] std::string titleFromWidgetKey(std::string_view key);
  [[nodiscard]] WidgetReferenceInfo
  widgetReferenceInfo(const Config& cfg, std::string_view name, bool includeManifestVersion = true);
  [[nodiscard]] std::vector<WidgetPickerEntry> widgetPickerEntries(const Config& cfg);
  [[nodiscard]] std::vector<WidgetSettingSpec> commonWidgetSettingSpecs();
  // `config` resolves a plugin [[widget]] type to its manifest-driven settings, and supplies the
  // discriminator for types whose gesture defaults depend on a setting (a volume widget bound to
  // the microphone). May be null when neither applies.
  [[nodiscard]] std::vector<WidgetSettingSpec> widgetSettingSpecs(std::string_view type, const WidgetConfig* config);

  enum class WidgetSheetCard : std::uint8_t { Options, Look, Actions };

  struct WidgetSheetRow {
    const WidgetSettingSpec* spec = nullptr;
    WidgetSheetCard card = WidgetSheetCard::Options;
    bool caption = false; // the row shows the setting's description
  };

  // The rows the bar widget sheet offers for `type`, in order, pointing into `specs`.
  [[nodiscard]] std::vector<WidgetSheetRow>
  widgetSheetRows(std::string_view type, const std::vector<WidgetSettingSpec>& specs);
  [[nodiscard]] bool widgetSettingIsVisible(
      const Config& config, std::string_view widgetName, const WidgetSettingSpec& spec,
      const std::vector<WidgetSettingSpec>& allSpecs, const WidgetSettingCapabilities& capabilities
  );

  // The schema of a type that has a definition of its own, made once; null for every other type.
  [[nodiscard]] const andromeda::config::schema::WidgetSettingSchema* typedWidgetSettingSchema(std::string_view type);
  // Schema projection (the validity half of the specs): the load asks the live plugin registry.
  [[nodiscard]] andromeda::config::schema::WidgetSettingSchema widgetSettingSchema(std::string_view type);
  // For `config validate`: a built-in type, or a plugin type of `pluginRegistry`. The live registry is left alone.
  [[nodiscard]] andromeda::config::schema::WidgetSettingSchema
  widgetSettingSchema(std::string_view type, scripting::PluginRegistry& pluginRegistry);
  // Semantic cross-field validation for a widget config entry. Nullopt means the
  // resolved options are valid or the widget type declares no semantic rule.
  [[nodiscard]] std::optional<std::string> validateWidgetSemantics(std::string_view type, const WidgetConfig* config);
  [[nodiscard]] std::optional<andromeda::config::schema::WidgetSettingField>
  findWidgetSettingField(std::string_view widgetType, std::string_view settingKey);

  [[nodiscard]] std::optional<WidgetSettingSpec>
  findWidgetSettingSpec(std::string_view widgetType, std::string_view settingKey);
  [[nodiscard]] std::optional<WidgetSettingSpec>
  findWidgetSettingSpec(std::string_view widgetType, std::string_view settingKey, const WidgetConfig* config);
  [[nodiscard]] bool widgetOverrideValueMatchesRegistryDefault(
      std::string_view widgetType, std::string_view settingKey, const ConfigOverrideValue& overrideValue
  );
  [[nodiscard]] bool widgetSettingOverrideIsEffective(
      std::string_view widgetName, std::string_view settingKey, const Config& withOverride,
      const Config& withoutOverride
  );

} // namespace settings
