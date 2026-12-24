#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The control grid of the quick sheet (rulebook 9.16): pages of three rows, each row two halves. A wide tile (pill)
// fills one half, round tiles stand three to a half, so both always share their edges.
namespace quick_tiles {

  inline constexpr std::size_t kRows = 3;
  inline constexpr std::size_t kHalves = 2;
  inline constexpr std::size_t kRoundPerHalf = 3;

  struct Tile {
    std::string id; // shortcut type
    bool wide = false;

    bool operator==(const Tile&) const = default;
  };

  struct Place {
    std::size_t page = 0;
    std::size_t row = 0;
    std::size_t half = 0;
    std::size_t slot = 0; // round tiles: position in the half; 0 for a wide tile

    bool operator==(const Place&) const = default;
  };

  // A tile with a page behind it starts wide: its body opens that page. The others start round.
  [[nodiscard]] inline bool wideByDefault(std::string_view id) {
    static constexpr std::array<std::string_view, 9> kWide{"wifi",     "bluetooth", "notification",  "nightlight",
                                                           "caffeine", "hotspot",   "power_profile", "mic_mute", "vpn"};
    return std::ranges::find(kWide, id) != kWide.end();
  }

  // A stored tile is its id; a size other than the default follows as ":wide" or ":round". Plugin ids hold a slash
  // and may hold a colon, so only these two endings are read as a size.
  [[nodiscard]] inline Tile parse(std::string_view stored) {
    for (const auto& [suffix, wide] : {std::pair{std::string_view(":wide"), true}, {std::string_view(":round"), false}}) {
      if (stored.size() > suffix.size() && stored.ends_with(suffix)) {
        return {.id = std::string(stored.substr(0, stored.size() - suffix.size())), .wide = wide};
      }
    }
    return {.id = std::string(stored), .wide = wideByDefault(stored)};
  }

  [[nodiscard]] inline std::string store(const Tile& tile) {
    if (tile.wide == wideByDefault(tile.id)) {
      return tile.id;
    }
    return tile.id + (tile.wide ? ":wide" : ":round");
  }

  // Where each tile stands, in order. A tile takes the first free place of the page in progress and starts a new page
  // when none is left; an earlier page is never filled again, so the order on screen follows the stored order.
  [[nodiscard]] inline std::vector<Place> place(const std::vector<Tile>& tiles) {
    // Free round slots of each half; a wide tile needs all of them.
    using Page = std::array<std::array<std::size_t, kHalves>, kRows>;
    Page used{};
    std::size_t page = 0;
    std::vector<Place> places;
    places.reserve(tiles.size());
    const auto take = [&](bool wide) -> bool {
      for (std::size_t row = 0; row < kRows; ++row) {
        for (std::size_t half = 0; half < kHalves; ++half) {
          std::size_t& taken = used[row][half];
          if (wide ? taken == 0 : taken < kRoundPerHalf) {
            places.push_back({.page = page, .row = row, .half = half, .slot = wide ? 0 : taken});
            taken = wide ? kRoundPerHalf : taken + 1;
            return true;
          }
        }
      }
      return false;
    };
    for (const Tile& tile : tiles) {
      if (!take(tile.wide)) {
        used = {};
        ++page;
        take(tile.wide);
      }
    }
    return places;
  }

} // namespace quick_tiles
