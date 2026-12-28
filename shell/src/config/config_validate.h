#pragma once

#include "config/config_origins.h"
#include "config/schema/diagnostics.h"
#include "config/schema/widget_schema.h"
#include "protocols/toml.h"

#include <string>
#include <string_view>
#include <unordered_set>

namespace andromeda::config {

  // Validates an already merged and normalized effective config table. This is the
  // shared, side-effect-free semantic validation pass used by live reload and the CLI.
  [[nodiscard]] schema::Diagnostics validateMergedConfig(const toml::table& merged, const ConfigOriginIndex& origins);

  // Loads and merges the config sources the same way ConfigService::loadAll does
  // (sorted *.toml in configDir, then the optional overrides.toml overrides) and
  // validates the result against the declarative schema + the widget setting
  // schema. Returns every issue found: syntax errors, unknown sections/keys, and
  // type/enum/range/color problems. Errors mean the config is invalid; warnings
  // are advisory (e.g. clamped ranges). Does not construct a ConfigService.
  [[nodiscard]] schema::Diagnostics
  validateConfigSources(std::string_view configDir, std::string_view settingsTomlPath);

  // Validates exactly one TOML file. No config directory is scanned and no
  // overrides.toml override layer is read.
  [[nodiscard]] schema::Diagnostics validateConfigFile(std::string_view path);

  // For the validators of features: one free-form table of settings against what its type takes. Unknown keys warn when
  // `flagUnknown`; a wrong value is an error, or fails `componentOwner` alone when that is set.
  void validateSettingsMap(
      const toml::table& settings, const schema::WidgetSettingSchema& fields, const std::string& base, bool flagUnknown,
      schema::Diagnostics& diag, const std::unordered_set<std::string>& ignoreKeys = {},
      std::string_view componentOwner = {}
  );

} // namespace andromeda::config
