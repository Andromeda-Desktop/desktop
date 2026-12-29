#pragma once

#include "protocols/toml.h"
#include "settings/config_diag.h"

#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <vector>

namespace andromeda::configmerge {

  struct EffectDeclaration {
    std::string name;
    toml::source_region source;
  };

  struct MergeResult {
    toml::table merged;
    std::vector<std::filesystem::path> loadedFiles;
    std::vector<ConfigDiagnostic> diagnostics;
    bool hadError = false;
    bool missingIncludes = false;
    bool missingOptionalIncludes = false;
    // Source order within a file, include expansion order across files. Captured before merging tables.
    std::vector<EffectDeclaration> presets;
    std::vector<EffectDeclaration> pools;
  };

  [[nodiscard]] MergeResult mergeWithIncludes(const std::filesystem::path& rootFile);
  void deepMerge(toml::table& base, toml::table&& overlay);
  // The modifier `Mod` stands for: `general.mod_key` of the first table that names one. For tables read before the config.
  [[nodiscard]] std::uint32_t modOf(std::initializer_list<const toml::table*> tables);
  // Removes from `base` the [keybinds] chords `overlay` spells another way ("Super+t" over "Mod+T"), before a merge.
  // `general.mod_key` of `including`, the file that pulls both in, decides over theirs.
  void dropRespelledKeybinds(toml::table& base, const toml::table& overlay, const toml::table& including = {});

} // namespace andromeda::configmerge
