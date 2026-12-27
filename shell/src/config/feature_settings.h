#pragma once

#include "config/feature_values.h"
#include "config/schema/engine.h"

#include <any>
#include <functional>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>

// How a feature hands its settings to the store. The feature owns the type, its defaults, its schema (keys, limits,
// retired keys, settings rows) and the two checks a schema cannot express; the store reads, writes, compares and
// validates it through this and never includes the feature.
namespace andromeda::config {

  struct FeatureSettings {
    std::string_view section; // the table that holds the feature's own: "shell" for [shell.launcher]
    schema::Field<FeatureValues> table;
    std::function<std::any()> defaults;
    std::function<bool(const std::any&, const std::any&)> equal;
    // After a load: drops what only the rest of the file (`root`) shows to be wrong. Empty: nothing to drop.
    std::function<void(std::any& settings, const toml::table& root, schema::Diagnostics& diag)> resolve;
    // What `config validate` and the config-error notice say beyond the schema. Empty: nothing.
    std::function<void(const toml::table& root, schema::Diagnostics& diag)> validate;
  };

  template <typename Settings>
  FeatureSettings declareSettings(
      std::string_view section, std::string_view key, const schema::Schema<Settings>& settingsSchema,
      void (*resolve)(std::type_identity_t<Settings>&, const toml::table& root, schema::Diagnostics& diag) = nullptr,
      void (*validate)(const toml::table& root, schema::Diagnostics& diag) = nullptr
  ) {
    FeatureSettings feature{
        .section = section,
        .table = schema::subTableAt<FeatureValues>(
            [](auto& values) -> auto& { return values.template get<Settings>(); }, key, settingsSchema
        ),
        .defaults = [] { return std::any(Settings{}); },
        .equal = [](const std::any& a,
                    const std::any& b) { return *std::any_cast<Settings>(&a) == *std::any_cast<Settings>(&b); },
        .resolve = nullptr,
        .validate = validate,
    };
    if (resolve != nullptr) {
      feature.resolve = [resolve](std::any& settings, const toml::table& root, schema::Diagnostics& diag) {
        resolve(*std::any_cast<Settings>(&settings), root, diag);
      };
    }
    return feature;
  }

  // Every feature that owns its settings, in the order their tables are read. Defined in app/feature_list.cpp: without
  // the list a program does not link, so no store can take a feature's keys for unknown ones.
  [[nodiscard]] std::span<const FeatureSettings* const> featureSettings();

  // The tables of the features inside `section`, as fields of the struct that holds their values.
  template <typename Struct>
  schema::Schema<Struct> featureTables(FeatureValues Struct::* member, std::string_view section) {
    schema::Schema<Struct> fields;
    for (const FeatureSettings* feature : featureSettings()) {
      if (feature->section == section) {
        fields.push_back(schema::fieldOfMember(member, feature->table));
      }
    }
    return fields;
  }

} // namespace andromeda::config
