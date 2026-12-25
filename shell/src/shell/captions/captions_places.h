#pragma once

#include <optional>
#include <string>
#include <string_view>

// The captions panel's place on each connector. All places share one state string, keyed inside it by connector
// name: a name such as eDP-1 is not a valid state key.
namespace captions_places {
  inline constexpr std::string_view kStateOwner = "captions";
  inline constexpr std::string_view kStateKey = "places";

  // Margins from the left and bottom edges of the output.
  struct Place {
    int left = 0;
    int bottom = 0;
    bool operator==(const Place&) const = default;
  };

  [[nodiscard]] std::optional<Place> read(std::string_view places, std::string_view connector);
  // `places` with this connector's place replaced.
  [[nodiscard]] std::string with(std::string_view places, std::string_view connector, Place place);
} // namespace captions_places
