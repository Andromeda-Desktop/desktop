#include "config/config_validate.h"

#include "config/config_merge.h"
#include "config/config_migrations.h"
#include "config/config_service.h"
#include "config/config_types.h"
#include "config/feature_settings.h"
#include "config/schema/config_sections.h"
#include "config/schema/engine.h"
#include "time/clock_text.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace andromeda::config {
  namespace {

    std::string formatBound(double value) {
      if (value == std::floor(value) && std::abs(value) < 1.0e15) {
        return std::to_string(static_cast<std::int64_t>(value));
      }
      return std::to_string(value);
    }

    // Merge config-dir *.toml (honoring [include]) then the state-dir overrides.toml,
    // mirroring loadAll's order. Syntax / missing-include errors are recorded and
    // merging continues with what parsed. `originsOut` collects each key's source
    // position in the same precedence order.
    toml::table mergeSources(
        std::string_view configDir, std::string_view settingsTomlPath, schema::Diagnostics& diag,
        std::vector<std::filesystem::path>& loadedFilesOut, ConfigOriginIndex& originsOut
    ) {
      auto mergeResult = mergeConfigWithIncludes(configDir, systemConfigDirs(configDir));
      toml::table merged = std::move(mergeResult.merged);
      loadedFilesOut = std::move(mergeResult.loadedFiles);
      originsOut = std::move(mergeResult.origins);
      if (!mergeResult.firstError.empty()) {
        diag.fatalAt(std::move(mergeResult.firstErrorOrigin), "syntax", mergeResult.firstError, "config.syntax");
      }
      if (!settingsTomlPath.empty() && std::filesystem::exists(settingsTomlPath)) {
        const std::filesystem::path settingsFile{std::string(settingsTomlPath)};
        try {
          toml::table sidecar = toml::parse_file(settingsTomlPath);
          originsOut.record(settingsFile, sidecar);
          if (const auto version = storedConfigVersion(sidecar, diag); version.has_value()) {
            const int appliedVersion = applyPendingConfigMigrations(sidecar, merged, *version, diag);
            sidecar.insert_or_assign(kConfigVersionKey, static_cast<std::int64_t>(appliedVersion));
          }
          ConfigService::deepMerge(merged, sidecar);
        } catch (const toml::parse_error& e) {
          diag.fatalAt(parseErrorOrigin(e, settingsFile), "syntax", std::string(e.description()), "config.syntax");
        }
      }
      merged.erase(kConfigVersionKey);
      LegacyConfigIssues issues;
      normalizeLegacyConfig(merged, issues);
      for (const LegacyConfigIssue& issue : issues) {
        diag.warn(issue.path, issue.message);
      }
      return merged;
    }

    // custom_schedule promises a sunset/sunrise schedule. If the times cannot deliver one,
    // say so instead of silently scheduling by coordinates (or not at all).
    void validateLocation(const toml::table& merged, schema::Diagnostics& diag) {
      const auto* location = merged["location"].as_table();
      if (location == nullptr) {
        return;
      }

      const bool customSchedule = (*location)["custom_schedule"].value_or(false);
      for (const std::string_view key : {"sunset", "sunrise"}) {
        const std::string path = "location." + std::string(key);
        const auto value = (*location)[key].value<std::string>();
        const bool set = value.has_value() && !value->empty();
        if (set && !clock_text::normalizedClock(*value).has_value()) {
          const std::string message = "\"" + *value + "\" is not a time of day in HH:MM form";
          if (customSchedule) {
            diag.error(path, message, "location.clock.invalid");
          } else {
            diag.warn(path, message);
          }
        } else if (!set && customSchedule) {
          diag.error(
              path, "custom_schedule needs a " + std::string(key) + " time in HH:MM form", "location.clock.missing"
          );
        }
      }
    }

    // Shape-checks a file's [include] table. The merged config has [include]
    // stripped, so this runs on raw per-file tables (single-file validate, and the
    // per-loaded-file pass in validateConfigSources).
    void validateIncludeShape(const toml::table& tbl, schema::Diagnostics& diag) {
      if (!tbl.contains("include")) {
        return;
      }
      const auto* inc = tbl["include"].as_table();
      if (inc == nullptr) {
        diag.fatal("include", "[include] must be a table", "config.include.type");
        return;
      }
      for (const auto& [key, node] : *inc) {
        const std::string k(key.str());
        if (k == "autoload") {
          if (!node.is_boolean()) {
            diag.fatal("include.autoload", "must be a boolean", "config.include.type");
          }
        } else if (k == "files") {
          const auto* arr = node.as_array();
          if (arr == nullptr) {
            diag.fatal("include.files", "must be an array of strings", "config.include.type");
          } else {
            for (const auto& el : *arr) {
              if (!el.is_string()) {
                diag.fatal("include.files", "every entry must be a string", "config.include.type");
                break;
              }
            }
          }
        } else {
          diag.warn("include." + k, "unknown setting");
        }
      }
    }

    // collectUnknownKeys + a read into a defaulted struct: the former flags misspelled
    // keys, the latter surfaces enum/range warnings (and throws → error on bad values).
    void checkSection(const toml::table& root, const schema::SectionSpec& spec, schema::Diagnostics& diag) {
      const auto* tbl = root[spec.name].as_table();
      if (tbl == nullptr) {
        return;
      }
      std::vector<std::string> unknown;
      spec.collectUnknown(*tbl, unknown);
      for (const auto& path : unknown) {
        if (!spec.allowUnknownPaths.contains(path) && !isRetiredConfigPath(path)) {
          diag.warn(path, "unknown setting");
        }
      }
      try {
        spec.checkAgainstDefaults(*tbl, diag);
      } catch (const std::exception& e) {
        diag.error(std::string(spec.name), e.what());
      }
    }

    void
    rangeCheck(double value, const schema::WidgetSettingField& f, const std::string& path, schema::Diagnostics& d) {
      if (f.minValue && value < *f.minValue) {
        d.warn(path, "below minimum " + formatBound(*f.minValue));
      }
      if (f.maxValue && value > *f.maxValue) {
        d.warn(path, "above maximum " + formatBound(*f.maxValue));
      }
    }

    // Validate one widget setting value against its schema field. Type/color
    // problems are errors; out-of-range and bad-enum are advisory warnings
    // (matching the parser's clamp-and-continue behavior for known sections).
    void validateWidgetValue(
        const toml::node& node, const schema::WidgetSettingField& f, const std::string& path, schema::Diagnostics& diag,
        std::string_view componentOwner = {}
    ) {
      const auto reportError = [&](const std::string& errorPath, std::string message) {
        if (componentOwner.empty()) {
          diag.error(errorPath, std::move(message));
        } else {
          diag.componentError(errorPath, std::string(componentOwner), std::move(message));
        }
      };
      using schema::WidgetSettingType;
      switch (f.type) {
      case WidgetSettingType::Bool:
        if (!node.is_boolean()) {
          reportError(path, "expected a boolean");
        }
        break;
      case WidgetSettingType::Int:
        if (auto v = node.value<std::int64_t>()) {
          rangeCheck(static_cast<double>(*v), f, path, diag);
        } else {
          reportError(path, "expected an integer");
        }
        break;
      case WidgetSettingType::Double:
        if (auto v = node.value<double>()) {
          rangeCheck(*v, f, path, diag);
        } else {
          reportError(path, "expected a number");
        }
        break;
      case WidgetSettingType::OptionalDouble: {
        if (auto v = node.value<double>()) {
          rangeCheck(*v, f, path, diag);
        } else {
          const auto value = node.value<std::string>();
          if (!value.has_value() || *value != "auto") {
            reportError(path, "expected a number or \"auto\"");
          }
        }
        break;
      }
      case WidgetSettingType::String:
        if (!node.is_string()) {
          reportError(path, "expected a string");
        }
        break;
      case WidgetSettingType::StringList:
        if (const auto* arr = node.as_array()) {
          for (const auto& item : *arr) {
            if (!item.is_string()) {
              reportError(path, "expected a list of strings");
              break;
            }
          }
        } else {
          reportError(path, "expected a list of strings");
        }
        break;
      case WidgetSettingType::StringMap:
        if (const auto* table = node.as_table()) {
          for (const auto& [mapKey, mapValue] : *table) {
            const std::string entryPath = path + "." + std::string(mapKey.str());
            const auto value = mapValue.value<std::string>();
            if (!value.has_value()) {
              reportError(entryPath, "expected a string");
              continue;
            }
            if (f.refusesEntry == nullptr) {
              continue;
            }
            if (auto refusal = f.refusesEntry(mapKey.str(), *value); refusal.has_value()) {
              reportError(entryPath, std::move(*refusal));
            }
          }
        } else {
          reportError(path, "expected a table of strings");
        }
        break;
      case WidgetSettingType::Enum: {
        // Most selects store a string, but integer-valued ones (e.g. font_weight)
        // store an int — accept either and compare by string form.
        std::optional<std::string> value;
        if (auto v = node.value<std::string>()) {
          value = *v;
        } else if (auto i = node.value<std::int64_t>()) {
          value = std::to_string(*i);
        }
        if (!value) {
          reportError(path, "expected a string or integer");
        } else if (!std::ranges::contains(f.enumValues, *value)) {
          diag.warn(path, "\"" + *value + "\" is not one of the allowed values");
        }
        break;
      }
      case WidgetSettingType::Color:
        if (auto v = node.value<std::string>()) {
          try {
            (void)colorSpecFromConfigString(*v); // empty context: diag already carries the path
          } catch (const std::exception& e) {
            reportError(path, e.what());
          }
        } else {
          reportError(path, "expected a string color");
        }
        break;
      }
    }

    void validateCalendarSyntax(const toml::table& root, schema::Diagnostics& diag) {
      const auto* calendar = root["calendar"].as_table();
      if (calendar == nullptr) {
        return;
      }
      if ((*calendar)["accounts"].as_array() != nullptr) {
        diag.error("calendar.accounts", "calendar accounts now use [calendar.account.<id>] named tables");
      }
      const auto* accounts = (*calendar)["account"].as_table();
      if (accounts == nullptr) {
        return;
      }
      for (const auto& [id, node] : *accounts) {
        const auto* account = node.as_table();
        if (account == nullptr || !account->contains("url")) {
          continue;
        }
        diag.error(
            "calendar.account." + std::string(id.str()) + ".url",
            "CalDAV collection url was removed; use provider/server_url discovery syntax instead"
        );
      }
    }

    void appendMergedConfigDiagnostics(const toml::table& merged, schema::Diagnostics& diag) {
      for (const schema::SectionSpec& spec : schema::sections()) {
        checkSection(merged, spec, diag);
      }
      validateCalendarSyntax(merged, diag);
      ValidationScope scope;
      const auto validateFeatures = [&merged, &diag, &scope](bool atRoot) {
        for (const FeatureSettings* feature : featureSettings()) {
          if (feature->section.empty() == atRoot && feature->validate) {
            feature->validate(merged, diag, scope);
          }
        }
      };
      validateFeatures(false);
      validateLocation(merged, diag);
      validateFeatures(true);
      for (const HeldFeature* feature : heldFeatures()) {
        if (feature->validate != nullptr) {
          feature->validate(merged, diag, scope);
        }
      }
      validateIncludeShape(merged, diag);

      // Unknown top-level keys.
      for (const auto& [key, node] : merged) {
        (void)node;
        if (!schema::isKnownRootKey(key.str())) {
          diag.warn(std::string(key.str()), "unknown section");
        }
      }
    }

  } // namespace

  // Unknown keys are errors only for `flagUnknown` types (built-in, non-scripted); scripted widgets carry
  // user-defined settings.
  void validateSettingsMap(
      const toml::table& settings, const schema::WidgetSettingSchema& fields, const std::string& base, bool flagUnknown,
      schema::Diagnostics& diag, const std::unordered_set<std::string>& ignoreKeys, std::string_view componentOwner
  ) {
    for (const auto& [key, node] : settings) {
      const std::string keyStr(key.str());
      if (ignoreKeys.contains(keyStr)) {
        continue;
      }
      const auto field = std::ranges::find(fields, keyStr, &schema::WidgetSettingField::key);
      if (field == fields.end()) {
        const std::string path = std::format("{}.{}", base, keyStr);
        if (flagUnknown && !isRetiredConfigPath(path)) {
          diag.warn(path, "unknown setting");
        }
        continue;
      }
      validateWidgetValue(node, *field, std::format("{}.{}", base, keyStr), diag, componentOwner);
    }
  }

  schema::Diagnostics validateConfigSources(std::string_view configDir, std::string_view settingsTomlPath) {
    schema::Diagnostics diag;
    std::vector<std::filesystem::path> loadedFiles;
    ConfigOriginIndex origins;
    const toml::table merged = mergeSources(configDir, settingsTomlPath, diag, loadedFiles, origins);
    // [include] is stripped from the merged table, so validate each loaded file's
    // raw [include] shape directly (covers root and subdirectory includes).
    for (const auto& file : loadedFiles) {
      try {
        const toml::table raw = toml::parse_file(file.string());
        validateIncludeShape(raw, diag);
      } catch (const toml::parse_error&) {
        // Syntax errors were already reported during the merge.
      }
    }
    appendMergedConfigDiagnostics(merged, diag);
    origins.annotate(diag);
    return diag;
  }

  schema::Diagnostics validateConfigFile(std::string_view path) {
    schema::Diagnostics diag;
    const std::filesystem::path file{std::string(path)};
    toml::table parsed;
    try {
      parsed = toml::parse_file(path);
    } catch (const toml::parse_error& e) {
      diag.fatalAt(parseErrorOrigin(e, file), "syntax", std::string(e.description()), "config.syntax");
      return diag;
    }

    // Indexed before normalizeLegacyConfig rewrites keys, so legacy warnings still
    // resolve to the spelling the file actually uses.
    ConfigOriginIndex origins;
    origins.record(file, parsed);

    LegacyConfigIssues issues;
    normalizeLegacyConfig(parsed, issues);
    for (const LegacyConfigIssue& issue : issues) {
      diag.warn(issue.path, issue.message);
    }
    appendMergedConfigDiagnostics(parsed, diag);
    origins.annotate(diag);
    return diag;
  }

  schema::Diagnostics validateMergedConfig(const toml::table& merged, const ConfigOriginIndex& origins) {
    schema::Diagnostics diag;
    appendMergedConfigDiagnostics(merged, diag);
    origins.annotate(diag);
    return diag;
  }

} // namespace andromeda::config
