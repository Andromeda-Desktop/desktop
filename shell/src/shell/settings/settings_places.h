#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace settings {

  // A page of the Settings window, or a row a page draws by hand: neither is in the registry, and search finds both.
  struct SettingsPlace {
    std::string_view page;
    // Translation key of the row's label; empty for the page itself.
    std::string_view label;
    // Other words people type for it, folded for search: lower case, no accents.
    std::string_view words;
  };

  struct PlaceHit {
    const SettingsPlace* place = nullptr;
    // On the scale of SearchHit::rank; lower is better.
    int rank = 0;
  };

  [[nodiscard]] std::span<const SettingsPlace> settingsPlaces();
  [[nodiscard]] std::vector<PlaceHit> matchPlaces(std::string_view text);
  // The row's own label, or the page's name.
  [[nodiscard]] std::string settingsPlaceTitle(const SettingsPlace& place);
  // "place:<page>[/<label key>]", which SettingsWindow::open and the launcher take.
  [[nodiscard]] std::string settingsPlaceId(const SettingsPlace& place);
  [[nodiscard]] const SettingsPlace* settingsPlaceFromId(std::string_view id);

} // namespace settings
