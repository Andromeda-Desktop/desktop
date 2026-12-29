#include "config/schema/config_schema.h"

#include "config/config_types.h"
#include "config/feature_settings.h"
#include "config/schema/config_sections.h"
#include "config/schema/diagnostics.h"
#include "config/schema/engine.h"
#include "config/schema/ranges.h"
#include "core/input/key_chord.h"
#include "util/file_utils.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <format>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace andromeda::config::schema {

  const Schema<ShellConfig>& shellSchema() {
    static const Schema<ShellConfig> own = {
        // Retired keys (no upstream server calls): read and dropped so old configs load without a warning.
        retiredField<ShellConfig>("external_ip_enabled"),
        retiredField<ShellConfig>("telemetry_enabled"),
        // Retired keys (Andromeda only): read and dropped so old configs load without a warning.
        retiredField<ShellConfig>("settings_show_advanced"),
        retiredField<ShellConfig>("umbriel_overview_type_to_launch_enabled"),
        retiredField<ShellConfig>("niri_overview_type_to_launch_enabled"),
        retiredField<ShellConfig>("niri_overview_close_on_launch_enabled"),
        retiredField<ShellConfig>("andromeda_overview_type_to_launch_enabled"),
    };
    // Warnings come in the order of the fields.
    static const Schema<ShellConfig> s = withFeatures(own, &ShellConfig::features, "shell");
    return s;
  }

  namespace {
    // Run collectUnknownKeys for `section`'s schema; false if the section name is
    // unknown. The single dispatch from a section name to its schema.
    bool collectUnknownInSection(std::string_view section, const toml::table& tbl, std::vector<std::string>& unknown) {
      if (const SectionSpec* spec = findSection(section); spec != nullptr) {
        spec->collectUnknown(tbl, unknown);
        return true;
      }
      return false;
    }

  } // namespace

  bool isKnownConfigPath(const std::vector<std::string>& path) {
    if (path.empty()) {
      return false;
    }
    const std::string& section = path[0];

    // A section whose paths its collectUnknown cannot answer.
    if (const SectionSpec* spec = findSection(section); spec != nullptr && spec->knowsPath) {
      return spec->knowsPath(path);
    }

    if (path.size() < 2) {
      return false; // a bare section is not a setting path
    }
    std::vector<std::string> unknown;
    if (!collectUnknownInSection(section, nestedFromPath(path, 1), unknown)) {
      return false; // unknown section
    }
    return unknown.empty();
  }

  std::vector<std::string> settingPaths() {
    std::vector<std::string> paths;
    for (const SectionSpec& spec : sections()) {
      spec.listPaths(paths);
      paths.insert(paths.end(), spec.allowUnknownPaths.begin(), spec.allowUnknownPaths.end());
    }
    return paths;
  }

} // namespace andromeda::config::schema
