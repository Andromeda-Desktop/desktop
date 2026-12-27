#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace settings {

  // A part of a Settings page, or a row a part draws by hand: neither is in the registry, and search finds both.
  struct SettingsPlace {
    std::string_view part;
    // Translation key of the row's label; empty for the part itself.
    std::string_view label;
    // Other words people type for it, folded for search: lower case, no accents.
    std::string_view words;
    // The page the row is on where that opens from the part, for now only "android"; empty for the part's own page.
    std::string_view page = {};
  };

  struct PlaceHit {
    const SettingsPlace* place = nullptr;
    // On the scale of SearchHit::rank; lower is better.
    int rank = 0;
  };

  [[nodiscard]] std::span<const SettingsPlace> settingsPlaces();
  [[nodiscard]] std::vector<PlaceHit> matchPlaces(std::string_view text);
  // The row's own label, or the part's name.
  [[nodiscard]] std::string settingsPlaceTitle(const SettingsPlace& place);
  // "place:<part>[/<label key>]", which SettingsWindow::open and the launcher take.
  [[nodiscard]] std::string settingsPlaceId(const SettingsPlace& place);
  [[nodiscard]] const SettingsPlace* settingsPlaceFromId(std::string_view id);

} // namespace settings
