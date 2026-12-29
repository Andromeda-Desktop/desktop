#pragma once

#include "config/color_spec.h"
#include "config/override_value.h"
#include "config/schema/widget_schema.h"
#include "config/widget_setting_value.h"

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

// How one setting of a bar widget, a placed widget or a plugin is described and compared.
namespace settings {

  // How a setting is rendered in the settings UI. Distinct from the schema's
  // WidgetSettingType (the value/validation type): File/Folder/Glyph all carry a
  // String value, Select carries an Enum value, ColorSpec carries a Color value.
  enum class WidgetControlKind : std::uint8_t {
    Bool,
    Int,
    Double,
    OptionalDouble,
    String,
    File,
    Folder,
    // A day, as setting_date.h writes it.
    Date,
    Glyph,
    StringList,
    StringMap,
    Select,
    ColorSpec,
  };

  struct WidgetSettingSelectOption {
    std::string value;
    std::string labelKey; // i18n key, unless the owning spec sets `literalLabels` (then a literal label)
  };

  struct WidgetSettingVisibilityCondition {
    std::string key;
    std::vector<std::string> values;
    // When true, matches a non-empty string or string list (values are ignored).
    bool nonEmpty = false;
  };

  struct WidgetSettingVisibility {
    std::vector<WidgetSettingVisibilityCondition> any; // visible if any alternative matches (empty = unconstrained)
    std::vector<WidgetSettingVisibilityCondition> all; // additionally requires every condition to match

    WidgetSettingVisibility() = default;
    WidgetSettingVisibility(std::string key, std::vector<std::string> values)
        : any{WidgetSettingVisibilityCondition{std::move(key), std::move(values)}} {}
    WidgetSettingVisibility(std::initializer_list<WidgetSettingVisibilityCondition> alternatives) : any(alternatives) {}
  };

  enum class WidgetSettingOptionSource : std::uint8_t {
    Static,
    BatteryDevices,
  };

  enum class WidgetSettingCapability : std::uint8_t {
    TaskbarWorkspaceGrouping,
  };

  struct WidgetSettingCapabilities {
    bool taskbarWorkspaceGrouping = false;
  };

  // UI-only overlay for a widget setting. It can be attached to a typed widget
  // field without making presentation part of that field's value/schema contract.
  struct WidgetSettingPresentation {
    WidgetControlKind control = WidgetControlKind::String;
    std::string labelKey;
    std::string descriptionKey;
    std::string literalLabel;       // when non-empty, used verbatim instead of tr(labelKey)
    std::string literalDescription; // when non-empty, used verbatim instead of tr(descriptionKey)
    std::string note;               // literal: a line under the control, as what keeps the setting from showing
    bool literalLabels = false;     // when true, option.labelKey holds a literal label (not an i18n key)
    // Statically declared select options. A non-static option source appends
    // runtime options, with these values taking precedence on duplicates.
    std::vector<WidgetSettingSelectOption> options;
    WidgetSettingOptionSource optionSource = WidgetSettingOptionSource::Static;
    std::optional<WidgetSettingCapability> requiresCapability;
    bool advanced = false;
    bool segmented = false;              // applies when control == Select
    bool integerValue = false;           // applies when control == Select
    bool stepper = false;                // applies when control == Int
    std::string valueSuffix;             // applies when control == Int && stepper
    bool allowCustomColor = true;        // applies when control == ColorSpec
    std::vector<std::string> extensions; // applies when control == File
    std::optional<WidgetSettingVisibility> visibleWhen;
    bool horizontalBarOnly = false; // hide on left/right bars (e.g. media album-art-only)
  };

  // Complete setting description.
  struct WidgetSettingSpec : WidgetSettingPresentation {
    andromeda::config::schema::WidgetSettingField schema;
  };

  // The schema (validation) value type behind a UI control kind.
  [[nodiscard]] andromeda::config::schema::WidgetSettingType schemaTypeForControl(WidgetControlKind control);

  // Two values of a setting: numbers by value, an int and a double alike.
  [[nodiscard]] bool widgetSettingValuesEqual(const WidgetSettingValue& a, const WidgetSettingValue& b);
  [[nodiscard]] bool configOverrideValueMatchesWidgetSetting(
      const ConfigOverrideValue& overrideValue, const WidgetSettingValue& settingValue
  );
  // Throws for the first color setting of `fields` whose value in `values` is no color; `prefix` leads its path.
  void checkColorSettings(
      const andromeda::config::schema::WidgetSettingSchema& fields,
      const std::unordered_map<std::string, WidgetSettingValue>& values, const std::string& prefix
  );

} // namespace settings
