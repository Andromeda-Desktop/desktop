#pragma once

#include "config/feature_values.h"
#include "config/schema/config_sections.h"
#include "config/schema/engine.h"

#include <algorithm>
#include <any>
#include <cstdint>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <typeindex>
#include <unordered_map>
#include <utility>
#include <vector>

class ConfigService;
class OverrideDraft;

// How a feature hands its settings to the store. The feature owns the type, its defaults, its schema (keys, limits,
// retired keys, settings rows) and the two checks a schema cannot express; the store reads, writes, compares and
// validates it through this and never includes the feature.
namespace andromeda::config {

  class StoredState;

  using TableMergeFn = void (*)(toml::table& base, const toml::table& overlay);

  // A table of named rows in a feature's table, with their order in the array under `orderKey` beside it
  // (OverrideRows): a row comes and goes as one value, and the order goes with the table.
  struct NamedRows {
    std::string_view key;
    std::string_view orderKey;
  };

  // What a path is among the tables a tablesInFiles hook lists. InEffect: a listed table that the config in effect has;
  // when no file and no override holds it, the program built it in, and its keys count one by one.
  enum class ListedTable : std::uint8_t { No, Yes, InEffect };

  // What the store does with the overrides on a feature's behalf.
  struct OverrideHooks {
    // Adds the path of each table of the feature that the user's files hold; `root` is those files merged.
    void (*tablesInFiles)(const toml::table& root, std::set<std::vector<std::string>>& paths) = nullptr;
    // Set with tablesInFiles.
    ListedTable (*listedTable)(const Config& config, const std::vector<std::string>& path) = nullptr;
    // The deepest listed table on a path that only the overrides hold stays when it runs empty.
    bool keepsEmptyTables = false;
    // An override at `path` says something also when it equals what stands below it.
    bool (*presenceIsSemantic)(const std::vector<std::string>& path) = nullptr;
    // After an edit that removed a value: repairs what the removal left broken.
    void (*tidyOverrides)(OverrideDraft& draft) = nullptr;
    // Whether the override at `path` changes anything, from the config with it and without it; nullopt when the path is
    // not the feature's, and the store then compares the two configs.
    std::optional<bool> (*overrideInEffect)(
        const std::vector<std::string>& path, const Config& with, const Config& without
    ) = nullptr;
  };

  // Values made once per validation and shared by the validators.
  class ValidationScope {
  public:
    // The `T` of this validation: what `make()` returns the first time one is asked for.
    template <typename T, typename Make> T& once(Make make) {
      std::shared_ptr<void>& made = m_values[std::type_index(typeid(T))];
      if (made == nullptr) {
        made = std::shared_ptr<T>(new T(make()));
      }
      return *static_cast<T*>(made.get());
    }

  private:
    std::unordered_map<std::type_index, std::shared_ptr<void>> m_values;
  };

  // The feature's name in the owner path of an error that fails one component: what follows `prefix`.
  [[nodiscard]] inline std::optional<std::string>
  componentOwnerId(std::string_view ownerPath, std::string_view prefix) {
    if (!ownerPath.starts_with(prefix) || ownerPath.size() <= prefix.size()) {
      return std::nullopt;
    }
    return std::string(ownerPath.substr(prefix.size()));
  }

  // Where the row of a feature at the root stands in sections(), which is in list order on either side.
  enum class RootPlace : std::uint8_t { BeforeStore, AfterStore };

  struct FeatureSettings {
    std::string_view section; // the table that holds the feature's own: "shell" for [shell.launcher], "" for the root
    RootPlace rootPlace = RootPlace::AfterStore; // read for a feature at the root
    schema::Field<FeatureValues> table;          // empty for a feature that hands over its row or has `keys`
    std::string_view name = {};                  // what the log calls a feature with `keys`
    std::vector<schema::Field<FeatureValues>> keys = {}; // keys that stand in the table of `section` itself
    std::optional<schema::SectionSpec> rootRow; // its row of sections(), for a feature at the root
    std::function<std::any()> defaults;
    std::function<bool(const std::any&, const std::any&)> equal;
    // After a load, also of no file at all: drops what only the rest of the file (`root`) shows to be wrong, and fills
    // what an absent key leaves empty. Empty: nothing to do.
    std::function<void(std::any& settings, const toml::table& root, schema::Diagnostics& diag)> resolve;
    // What `config validate` and the config-error notice say beyond the schema. A feature inside a section speaks right
    // after the sections, one at the root after the store's own cross-section checks. Empty: nothing.
    std::function<void(const toml::table& root, schema::Diagnostics& diag, ValidationScope& scope)> validate;
    // Puts the component that an error names by `ownerPath` back to what `active` has; false when the path is not the
    // feature's. Empty: none of its errors fails a component alone.
    bool (*restore)(Config& candidate, const Config& active, std::string_view ownerPath) = nullptr;
    // Merges `overlay` onto `base` for this table before the plain table merge handles the rest. Empty: plain merge.
    void (*merge)(toml::table& base, const toml::table& overlay, TableMergeFn mergeTable) = nullptr;
    NamedRows namedRows; // empty: none
    OverrideHooks overrides;
    // Copies what the settings give to another part of `config`, once the sections are read. Empty: nothing.
    std::function<void(Config& config)> amendConfig;
    // The line a load logs about the settings. Empty: none.
    std::string (*loadSummary)(const Config& config) = nullptr;
    // Makes the owner of the app-managed state the feature keeps in the settings files. Empty: it keeps none.
    std::unique_ptr<StoredState> (*makeState)(ConfigService& store) = nullptr;
  };

  // The name of the feature's table, or of the feature when its keys stand in the section's own.
  [[nodiscard]] inline std::string_view tableKey(const FeatureSettings& feature) {
    if (!feature.keys.empty()) {
      return feature.name;
    }
    return feature.rootRow ? feature.rootRow->name : feature.table.key;
  }

  // The path of the table `key` in the feature's table.
  [[nodiscard]] inline std::vector<std::string> tablePath(const FeatureSettings& feature, std::string_view key) {
    std::vector<std::string> path;
    if (!feature.section.empty()) {
      path.emplace_back(feature.section);
    }
    path.emplace_back(tableKey(feature));
    path.emplace_back(key);
    return path;
  }

  // A feature whose table the Schema describes, inside `section`: "shell" for [shell.<key>].
  template <typename Settings>
  FeatureSettings declareSettings(
      std::string_view section, std::string_view key, const schema::Schema<Settings>& settingsSchema,
      void (*resolve)(std::type_identity_t<Settings>&, const toml::table& root, schema::Diagnostics& diag) = nullptr,
      void (*validate)(const toml::table& root, schema::Diagnostics& diag, ValidationScope& scope) = nullptr,
      void (*merge)(toml::table& base, const toml::table& overlay, TableMergeFn mergeTable) = nullptr,
      NamedRows namedRows = {}
  ) {
    FeatureSettings feature{
        .section = section,
        .table = schema::subTableAt<FeatureValues>(
            [](auto& values) -> auto& { return values.template get<Settings>(); }, key, settingsSchema
        ),
        .rootRow = std::nullopt,
        .defaults = [] { return std::any(Settings{}); },
        .equal = [](const std::any& a,
                    const std::any& b) { return *std::any_cast<Settings>(&a) == *std::any_cast<Settings>(&b); },
        .resolve = nullptr,
        .validate = validate,
        .restore = nullptr,
        .merge = merge,
        .namedRows = namedRows,
        .overrides = {},
        .amendConfig = nullptr,
    };
    if (section.empty()) {
      feature.rootRow = schema::makeSection(
          key, [](auto& config) -> auto& { return config.features.template get<Settings>(); }, settingsSchema
      );
    }
    if (resolve != nullptr) {
      feature.resolve = [resolve](std::any& settings, const toml::table& root, schema::Diagnostics& diag) {
        resolve(*std::any_cast<Settings>(&settings), root, diag);
      };
    }
    return feature;
  }

  // A feature at the root whose table the Schema describes: [<key>].
  template <typename Settings>
  FeatureSettings declareSettings(
      RootPlace place, std::string_view key, const schema::Schema<Settings>& settingsSchema,
      void (*resolve)(std::type_identity_t<Settings>&, const toml::table& root, schema::Diagnostics& diag) = nullptr,
      void (*validate)(const toml::table& root, schema::Diagnostics& diag, ValidationScope& scope) = nullptr,
      void (*merge)(toml::table& base, const toml::table& overlay, TableMergeFn mergeTable) = nullptr,
      NamedRows namedRows = {}
  ) {
    FeatureSettings feature = declareSettings<Settings>("", key, settingsSchema, resolve, validate, merge, namedRows);
    feature.rootPlace = place;
    return feature;
  }

  // The second way in, for a feature at the root whose table no Schema describes: it hands over its own row of
  // sections() and its own equality, which also becomes the row's sectionEqual.
  template <typename Settings>
  FeatureSettings declareRootSection(
      RootPlace place, schema::SectionSpec row,
      bool (*equal)(const std::type_identity_t<Settings>&, const std::type_identity_t<Settings>&)
  ) {
    row.sectionEqual = [equal](const Config& a, const Config& b) {
      return equal(a.features.template get<Settings>(), b.features.template get<Settings>());
    };
    return FeatureSettings{
        .section = "",
        .rootPlace = place,
        .table = {},
        .rootRow = std::move(row),
        .defaults = [] { return std::any(Settings{}); },
        .equal = [equal](
                     const std::any& a, const std::any& b
                 ) { return equal(*std::any_cast<Settings>(&a), *std::any_cast<Settings>(&b)); },
        .resolve = nullptr,
        .validate = nullptr,
        .restore = nullptr,
        .merge = nullptr,
        .namedRows = {},
        .overrides = {},
        .amendConfig = nullptr,
    };
  }

  // A feature whose keys stand in the table of `section` itself, beside those of others: `lang` of [shell].
  template <typename Settings>
  FeatureSettings declareKeys(
      std::string_view section, std::string_view name, const schema::Schema<Settings>& settingsSchema
  ) {
    FeatureSettings feature{
        .section = section,
        .table = {},
        .name = name,
        .rootRow = std::nullopt,
        .defaults = [] { return std::any(Settings{}); },
        .equal = [](const std::any& a,
                    const std::any& b) { return *std::any_cast<Settings>(&a) == *std::any_cast<Settings>(&b); },
        .resolve = nullptr,
        .validate = nullptr,
        .namedRows = {},
        .overrides = {},
        .amendConfig = nullptr,
    };
    for (const schema::Field<Settings>& field : settingsSchema) {
      feature.keys.push_back(schema::fieldOfPart<FeatureValues>(
          [](auto& values) -> auto& { return values.template get<Settings>(); }, field
      ));
    }
    return feature;
  }

  // The features that own settings, in the order their tables are read. The final program defines it (the shell in
  // app/feature_list.cpp): without a list it does not link, so no store can take a feature's keys for unknown ones.
  [[nodiscard]] std::span<const FeatureSettings* const> featureSettings();

  // Each feature's amendConfig.
  inline void amendForFeatures(Config& config) {
    for (const FeatureSettings* feature : featureSettings()) {
      if (feature->amendConfig) {
        feature->amendConfig(config);
      }
    }
  }

  // What every load ends with, also a load of no file (`root` empty): each feature's resolve hook.
  inline void resolveFeatures(Config& config, const toml::table& root, schema::Diagnostics& diag) {
    for (FeatureValues* values : {&config.shell.features, &config.features}) {
      for (auto& [feature, settings] : values->values()) {
        if (feature->resolve) {
          feature->resolve(settings, root, diag);
        }
      }
    }
  }

  // `fields`, the store's own of `section`, then the keys and then the tables of the section's features, each in list
  // order.
  template <typename Struct>
  schema::Schema<Struct>
  withFeatures(schema::Schema<Struct> fields, FeatureValues Struct::* member, std::string_view section) {
    for (const FeatureSettings* feature : featureSettings()) {
      if (feature->section == section) {
        for (const schema::Field<FeatureValues>& key : feature->keys) {
          fields.push_back(schema::fieldOfPart<Struct>(member, key));
        }
      }
    }
    for (const FeatureSettings* feature : featureSettings()) {
      if (feature->section == section && feature->keys.empty()) {
        fields.push_back(schema::fieldOfPart<Struct>(member, feature->table));
      }
    }
    return fields;
  }

} // namespace andromeda::config
