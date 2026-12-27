#pragma once

#include "shell/settings/settings_places.h"
#include "shell/settings/settings_registry.h"

#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace settings {
  struct SearchHit {
    const SettingEntry* entry;
    int rank;
    std::vector<std::string> bars;
  };

  [[nodiscard]] std::vector<SearchHit> matchSettings(
      const std::vector<SettingEntry>& registry, const Config& config, std::string_view text
  );

  // One line of the result list: a registry row, or a page or a row its page draws by hand.
  using SearchResult = std::variant<SearchHit, PlaceHit>;
  // Both kinds in one order, best first; of two equally good hits the page or hand-drawn row leads.
  [[nodiscard]] std::vector<SearchResult>
  searchSettings(const std::vector<SettingEntry>& registry, const Config& config, std::string_view text);
} // namespace settings
