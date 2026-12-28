#include "widgets/plugin_setting_specs.h"

#include "config/config_validate.h"
#include "config/widget_config.h"
#include "i18n/i18n.h"
#include "scripting/plugin_i18n.h"
#include "scripting/plugin_manager.h"
#include "scripting/plugin_panel_shell.h"
#include "scripting/plugin_registry.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>

namespace settings {
  namespace schema = andromeda::config::schema;

  namespace {

    using i18n::tr;

    void readPluginSettings(const toml::table& tbl, Config& config, schema::Diagnostics& /*diag*/) {
      auto& byPlugin = config.features.get<PluginSettings>().byPlugin;
      for (const auto& [pluginId, pluginNode] : tbl) {
        const auto* perPlugin = pluginNode.as_table();
        if (perPlugin == nullptr) {
          continue;
        }
        auto& bucket = byPlugin[std::string(pluginId.str())];
        for (const auto& [key, value] : *perPlugin) {
          if (auto parsed = andromeda::config::readWidgetSettingValue(value); parsed.has_value()) {
            bucket[std::string(key.str())] = std::move(*parsed);
          }
        }
      }
    }

    toml::table writePluginSettings(const Config& config) {
      toml::table table;
      for (const auto& [pluginId, settings] : config.features.get<PluginSettings>().byPlugin) {
        toml::table perPlugin;
        for (const auto& [key, value] : settings) {
          andromeda::config::insertWidgetSettingValue(perPlugin, key, value);
        }
        table.insert_or_assign(pluginId, std::move(perPlugin));
      }
      return table;
    }

    // Compares numbers by value: 1 and 1.0 are the same setting.
    bool pluginSettingsEqual(const PluginSettings& a, const PluginSettings& b) {
      return a.byPlugin.size() == b.byPlugin.size() && std::ranges::all_of(a.byPlugin, [&](const auto& entry) {
               const auto it = b.byPlugin.find(entry.first);
               return it != b.byPlugin.end() && andromeda::config::storedSettingsEqual(entry.second, it->second);
             });
    }

    void validatePluginSettings(
        const toml::table& root, schema::Diagnostics& diag, andromeda::config::ValidationScope& scope
    ) {
      const auto* pluginSettings = root["plugin_settings"].as_table();
      if (pluginSettings == nullptr) {
        return;
      }
      for (const auto& [pluginId, node] : *pluginSettings) {
        const auto* perPlugin = node.as_table();
        if (perPlugin == nullptr) {
          continue;
        }
        const std::string idStr(pluginId.str());
        const std::string base = "plugin_settings." + idStr;
        const auto& pluginRegistry =
            scope.once<scripting::PluginRegistry>([&root] { return scripting::candidatePluginRegistry(root); });
        const scripting::PluginManifest* manifest = pluginRegistry.findManifest(idStr);
        if (manifest == nullptr) {
          diag.warn(base, "no loaded plugin with this id");
          continue;
        }
        schema::WidgetSettingSchema fields;
        for (const auto& spec : manifestSettingSpecs(manifest->settings)) {
          fields.push_back(spec.schema);
        }
        for (const auto& entry : manifest->entries) {
          if (entry.kind != scripting::PluginEntryKind::Panel) {
            continue;
          }
          for (const auto& spec : pluginPanelShellSettingSpecs(entry)) {
            fields.push_back(spec.schema);
          }
          for (const auto& spec : manifestSettingSpecs(entry.settings)) {
            if (scripting::isPanelShellSettingKey(entry.id, spec.schema.key)) {
              continue;
            }
            fields.push_back(spec.schema);
          }
        }
        andromeda::config::validateSettingsMap(*perPlugin, fields, base, /*flagUnknown=*/true, diag);
      }
    }

    // The manifest-declared default for a plugin-level setting key, mirroring the
    // plugin settings editor's spec assembly: plugin [[setting]] fields first, then
    // each [[panel]] entry's shell placement specs and panel-declared fields.
    std::optional<WidgetSettingValue> pluginSettingDefault(std::string_view pluginId, std::string_view settingKey) {
      const auto* manifest = scripting::PluginRegistry::instance().findManifest(pluginId);
      if (manifest == nullptr) {
        return std::nullopt;
      }
      const auto fieldDefault =
          [&](const std::vector<scripting::ManifestField>& fields) -> std::optional<WidgetSettingValue> {
        const auto it = std::ranges::find_if(fields, [&](const scripting::ManifestField& field) {
          return field.key == settingKey;
        });
        if (it == fields.end()) {
          return std::nullopt;
        }
        return it->defaultValue();
      };
      if (auto value = fieldDefault(manifest->settings)) {
        return value;
      }
      for (const auto& entry : manifest->entries) {
        if (entry.kind != scripting::PluginEntryKind::Panel) {
          continue;
        }
        for (const auto& spec : pluginPanelShellSettingSpecs(entry)) {
          if (spec.schema.key == settingKey) {
            return spec.schema.defaultValue;
          }
        }
        if (auto value = fieldDefault(entry.settings)) {
          return value;
        }
      }
      return std::nullopt;
    }

    std::optional<bool>
    overrideInEffect(const std::vector<std::string>& path, const Config& withOverride, const Config& withoutOverride) {
      // {"plugin_settings", pluginId, key}; pluginId is "author/plugin".
      if (path.size() != 3 || path[0] != "plugin_settings") {
        return std::nullopt;
      }
      return pluginSettingOverrideIsEffective(path[1], path[2], withOverride, withoutOverride);
    }

  } // namespace

  std::vector<WidgetSettingSpec> manifestSettingSpecs(
      const std::vector<scripting::ManifestField>& fields, const scripting::PluginTranslationCatalog* translations
  ) {
    // Host-injected panel shell fields carry no label key; their labels come from
    // pluginPanelShellSettingSpecs() and callers drop the specs produced here.
    const auto translate = [&](const std::string& key) {
      if (key.empty() || translations == nullptr) {
        return key;
      }
      return translations->translate(key);
    };

    std::vector<WidgetSettingSpec> specs;
    specs.reserve(fields.size());
    for (const auto& field : fields) {
      WidgetSettingSpec spec;
      spec.schema.key = field.key;
      spec.literalLabel = translate(field.labelKey);
      spec.literalDescription = translate(field.descriptionKey);
      spec.advanced = field.advanced;
      spec.schema.minValue = field.minValue;
      spec.schema.maxValue = field.maxValue;
      spec.schema.step = field.step;

      switch (field.type) {
      case scripting::ManifestFieldType::Bool:
        spec.control = WidgetControlKind::Bool;
        spec.schema.defaultValue = field.boolDefault;
        break;
      case scripting::ManifestFieldType::Int:
        spec.control = WidgetControlKind::Int;
        spec.schema.defaultValue = static_cast<std::int64_t>(field.numberDefault);
        break;
      case scripting::ManifestFieldType::Double:
        spec.control = WidgetControlKind::Double;
        spec.schema.defaultValue = field.numberDefault;
        break;
      case scripting::ManifestFieldType::StringList:
        spec.control = WidgetControlKind::StringList;
        spec.schema.defaultValue = field.stringListDefault;
        break;
      case scripting::ManifestFieldType::StringMap:
        spec.control = WidgetControlKind::StringMap;
        spec.schema.defaultValue = field.stringMapDefault;
        break;
      case scripting::ManifestFieldType::File:
        spec.control = WidgetControlKind::File;
        spec.schema.defaultValue = field.stringDefault;
        spec.extensions = field.extensions;
        break;
      case scripting::ManifestFieldType::Folder:
        spec.control = WidgetControlKind::Folder;
        spec.schema.defaultValue = field.stringDefault;
        break;
      case scripting::ManifestFieldType::Select:
        spec.control = WidgetControlKind::Select;
        spec.schema.defaultValue = field.stringDefault;
        spec.literalLabels = true;
        for (const auto& opt : field.options) {
          spec.schema.enumValues.push_back(opt.value);
          spec.options.push_back(WidgetSettingSelectOption{.value = opt.value, .labelKey = translate(opt.labelKey)});
        }
        break;
      case scripting::ManifestFieldType::Color:
        spec.control = WidgetControlKind::ColorSpec;
        spec.schema.defaultValue = field.stringDefault;
        break;
      case scripting::ManifestFieldType::Glyph:
        spec.control = WidgetControlKind::Glyph;
        spec.schema.defaultValue = field.stringDefault;
        break;
      case scripting::ManifestFieldType::String:
      default:
        spec.control = WidgetControlKind::String;
        spec.schema.defaultValue = field.stringDefault;
        break;
      }
      spec.schema.type = schemaTypeForControl(spec.control);

      if (field.visibleWhen.has_value()) {
        spec.visibleWhen = WidgetSettingVisibility{field.visibleWhen->key, field.visibleWhen->values};
      }
      specs.push_back(std::move(spec));
    }
    return specs;
  }

  std::vector<WidgetSettingSpec> pluginPanelShellSettingSpecs(const scripting::PluginEntry& entry) {
    if (entry.kind != scripting::PluginEntryKind::Panel) {
      return {};
    }
    const std::string placementKey = scripting::panelShellSettingKey(entry.id, "placement");
    const std::string positionKey = scripting::panelShellSettingKey(entry.id, "position");
    const std::string openNearClickKey = scripting::panelShellSettingKey(entry.id, "open_near_click");
    const std::string layerKey = scripting::panelShellSettingKey(entry.id, "layer");
    const std::string entryTitle = entry.id;
    const auto entryPrefix = [&](std::string_view suffix) {
      std::string label = entryTitle;
      label.append(" · ");
      label.append(suffix);
      return label;
    };

    auto placementSpec = [&](const scripting::ManifestField* field) {
      WidgetSettingSpec spec;
      spec.schema.key = placementKey;
      spec.literalLabel = entryPrefix(tr("settings.plugins.panels.placement.label"));
      spec.literalDescription = tr("settings.plugins.panels.placement.description");
      spec.control = WidgetControlKind::Select;
      spec.segmented = true;
      spec.literalLabels = true;
      spec.schema.defaultValue = field != nullptr ? field->defaultValue() : entry.panelPlacementDefault;
      spec.options = {
          {"attached", tr("settings.options.shell.panel-placement.attached")},
          {"floating", tr("settings.options.shell.panel-placement.floating")},
      };
      for (const auto& option : spec.options) {
        spec.schema.enumValues.push_back(option.value);
      }
      spec.schema.type = schemaTypeForControl(spec.control);
      return spec;
    };

    auto positionSpec = [&](const scripting::ManifestField* field) {
      WidgetSettingSpec spec;
      spec.schema.key = positionKey;
      spec.literalLabel = entryPrefix(tr("settings.plugins.panels.position.label"));
      spec.literalDescription = tr("settings.plugins.panels.position.description");
      spec.control = WidgetControlKind::Select;
      spec.literalLabels = true;
      spec.schema.defaultValue = field != nullptr ? field->defaultValue() : entry.panelPositionDefault;
      spec.options = {
          {"auto", tr("settings.options.panel-position.auto")},
          {"center", tr("settings.options.screen-position.center")},
          {"top_left", tr("settings.options.screen-position.top-left")},
          {"top_center", tr("settings.options.screen-position.top-center")},
          {"top_right", tr("settings.options.screen-position.top-right")},
          {"center_left", tr("settings.options.screen-position.center-left")},
          {"center_right", tr("settings.options.screen-position.center-right")},
          {"bottom_left", tr("settings.options.screen-position.bottom-left")},
          {"bottom_center", tr("settings.options.screen-position.bottom-center")},
          {"bottom_right", tr("settings.options.screen-position.bottom-right")},
      };
      for (const auto& option : spec.options) {
        spec.schema.enumValues.push_back(option.value);
      }
      spec.schema.type = schemaTypeForControl(spec.control);
      return spec;
    };

    auto layerSpec = [&](const scripting::ManifestField* field) {
      WidgetSettingSpec spec;
      spec.schema.key = layerKey;
      spec.literalLabel = entryPrefix(tr("settings.plugins.panels.layer.label"));
      spec.literalDescription = tr("settings.plugins.panels.layer.description");
      spec.control = WidgetControlKind::Select;
      spec.segmented = true;
      spec.literalLabels = true;
      spec.schema.defaultValue = field != nullptr ? field->defaultValue() : entry.panelLayerDefault;
      spec.options = {
          {"top", tr("settings.options.layer.top")},
          {"overlay", tr("settings.options.layer.overlay")},
      };
      for (const auto& option : spec.options) {
        spec.schema.enumValues.push_back(option.value);
      }
      spec.schema.type = schemaTypeForControl(spec.control);
      spec.visibleWhen = WidgetSettingVisibility{placementKey, {"floating"}};
      return spec;
    };

    auto openNearClickSpec = [&](const scripting::ManifestField* field) {
      WidgetSettingSpec spec;
      spec.schema.key = openNearClickKey;
      spec.literalLabel = entryPrefix(tr("settings.plugins.panels.open-near-click.label"));
      spec.literalDescription = tr("settings.plugins.panels.open-near-click.description");
      spec.control = WidgetControlKind::Bool;
      spec.schema.defaultValue = field != nullptr ? field->defaultValue() : entry.panelOpenNearClickDefault;
      spec.schema.type = schema::WidgetSettingType::Bool;
      spec.visibleWhen = WidgetSettingVisibility{
          {placementKey, {"attached"}},
          {positionKey, {"auto"}},
      };
      return spec;
    };

    const scripting::ManifestField* placementField = nullptr;
    const scripting::ManifestField* positionField = nullptr;
    const scripting::ManifestField* openNearClickField = nullptr;
    const scripting::ManifestField* layerField = nullptr;
    for (const auto& field : entry.settings) {
      if (field.key == placementKey) {
        placementField = &field;
      } else if (field.key == positionKey) {
        positionField = &field;
      } else if (field.key == openNearClickKey) {
        openNearClickField = &field;
      } else if (field.key == layerKey) {
        layerField = &field;
      }
    }

    return {
        placementSpec(placementField),
        positionSpec(positionField),
        layerSpec(layerField),
        openNearClickSpec(openNearClickField),
    };
  }

  bool pluginSettingOverrideIsEffective(
      std::string_view pluginId, std::string_view settingKey, const Config& withOverride, const Config& withoutOverride
  ) {
    const auto valueInConfig = [&](const Config& cfg) -> std::optional<WidgetSettingValue> {
      const auto& byPlugin = cfg.features.get<PluginSettings>().byPlugin;
      const auto pluginIt = byPlugin.find(std::string(pluginId));
      if (pluginIt == byPlugin.end()) {
        return std::nullopt;
      }
      const auto keyIt = pluginIt->second.find(std::string(settingKey));
      if (keyIt == pluginIt->second.end()) {
        return std::nullopt;
      }
      return keyIt->second;
    };
    const auto withValue = valueInConfig(withOverride);
    const auto withoutValue = valueInConfig(withoutOverride);
    if (!withValue.has_value() && !withoutValue.has_value()) {
      return false;
    }

    const auto defaultValue = pluginSettingDefault(pluginId, settingKey);
    if (!defaultValue.has_value()) {
      // Unknown key (plugin not loaded or stale override): presence alone decides.
      if (!withValue.has_value() || !withoutValue.has_value()) {
        return true;
      }
      return !widgetSettingValuesEqual(*withValue, *withoutValue);
    }
    return !widgetSettingValuesEqual(withValue.value_or(*defaultValue), withoutValue.value_or(*defaultValue));
  }

  const andromeda::config::FeatureSettings& pluginSettingsFeature() {
    static const andromeda::config::FeatureSettings feature = [] {
      schema::SectionSpec row{
          .name = "plugin_settings",
          .read = readPluginSettings,
          .write = writePluginSettings,
          // `validate` gives all of this section's warnings.
          .collectUnknown = [](const toml::table&, std::vector<std::string>&) {},
          .listPaths = [](std::vector<std::string>&) {},
          .checkAgainstDefaults = [](const toml::table&, schema::Diagnostics&) {},
          .sectionEqual = {},
          .allowUnknownPaths = {},
          .knowsPath = [](const std::vector<std::string>& path) { return path.size() <= 3; },
      };
      andromeda::config::FeatureSettings declared = andromeda::config::declareRootSection<PluginSettings>(
          andromeda::config::RootPlace::AfterStore, std::move(row), pluginSettingsEqual
      );
      declared.validate = validatePluginSettings;
      declared.overrides = {.overrideInEffect = overrideInEffect};
      return declared;
    }();
    return feature;
  }

} // namespace settings
