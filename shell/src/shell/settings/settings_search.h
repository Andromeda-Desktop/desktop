#pragma once

#include "shell/settings/settings_registry.h"

namespace settings {
  struct SearchHit {
    const SettingEntry* entry;
    int rank;
    std::vector<std::string> bars;
  };

  [[nodiscard]] std::vector<SearchHit> matchSettings(
      const std::vector<SettingEntry>& registry, const Config& config, std::string_view text
  );
} // namespace settings
