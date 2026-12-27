#pragma once

#include "config/feature_values.h"
#include "config/schema/engine.h"

#include <algorithm>
#include <any>
#include <format>
#include <functional>
#include <iterator>
#include <span>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>

// How a feature hands its settings to the store. The feature owns the type, its defaults, its schema (keys, limits,
// retired keys, settings rows) and the two checks a schema cannot express; the store reads, writes, compares and
// validates it through this and never includes the feature.
namespace andromeda::config {

  using TableMergeFn = void (*)(toml::table& base, const toml::table& overlay);

  struct FeatureSettings {
    std::string_view section; // the table that holds the feature's own: "shell" for [shell.launcher]
    std::string_view after;   // the key of `section` that its table follows: the place of its warnings
    schema::Field<FeatureValues> table;
    std::function<std::any()> defaults;
    std::function<bool(const std::any&, const std::any&)> equal;
    // After a load: drops what only the rest of the file (`root`) shows to be wrong. Empty: nothing to drop.
    std::function<void(std::any& settings, const toml::table& root, schema::Diagnostics& diag)> resolve;
    // What `config validate` and the config-error notice say beyond the schema. Empty: nothing.
    std::function<void(const toml::table& root, schema::Diagnostics& diag)> validate;
    // Merges `overlay` onto `base` for this table before the plain table merge handles the rest. Empty: plain merge.
    void (*merge)(toml::table& base, const toml::table& overlay, TableMergeFn mergeTable) = nullptr;
  };

  template <typename Settings>
  FeatureSettings declareSettings(
      std::string_view section, std::string_view key, std::string_view after,
      const schema::Schema<Settings>& settingsSchema,
      void (*resolve)(std::type_identity_t<Settings>&, const toml::table& root, schema::Diagnostics& diag) = nullptr,
      void (*validate)(const toml::table& root, schema::Diagnostics& diag) = nullptr,
      void (*merge)(toml::table& base, const toml::table& overlay, TableMergeFn mergeTable) = nullptr
  ) {
    FeatureSettings feature{
        .section = section,
        .after = after,
        .table = schema::subTableAt<FeatureValues>(
            [](auto& values) -> auto& { return values.template get<Settings>(); }, key, settingsSchema
        ),
        .defaults = [] { return std::any(Settings{}); },
        .equal = [](const std::any& a,
                    const std::any& b) { return *std::any_cast<Settings>(&a) == *std::any_cast<Settings>(&b); },
        .resolve = nullptr,
        .validate = validate,
        .merge = merge,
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

  // `fields`, the store's own of `section`, with each feature's table of that section after the key it names: one of
  // `fields`, or the table of a feature listed before it. Throws std::logic_error when neither has that key.
  template <typename Struct>
  schema::Schema<Struct>
  withFeatureTables(schema::Schema<Struct> fields, FeatureValues Struct::* member, std::string_view section) {
    for (const FeatureSettings* feature : featureSettings()) {
      if (feature->section != section) {
        continue;
      }
      const auto previous = std::ranges::find(fields, feature->after, &schema::Field<Struct>::key);
      if (previous == fields.end()) {
        throw std::logic_error(std::format("[{}] has no key {} for a table to follow", section, feature->after));
      }
      fields.insert(std::next(previous), schema::fieldOfMember(member, feature->table));
    }
    return fields;
  }

} // namespace andromeda::config
