#pragma once

#include <chrono>
#include <string>
#include <string_view>
#include <vector>

namespace desktop_cards {

  // One dial of a world clock card.
  struct WorldClockFace {
    // The city of the zone; for the user's own time the weekday.
    std::string name;
    // "Today, +5:45"; the date for the user's own time.
    std::string line;
    // What the screen reader says.
    std::string time;
    int hour = 0;
    int minute = 0;
    // Between 6 in the evening and 6 in the morning the dial is dark.
    bool night = false;

    bool operator==(const WorldClockFace&) const = default;
  };

  // The face of `zone`, an IANA name; empty is the user's own. A zone the system does not know shows as the user's own.
  [[nodiscard]] WorldClockFace worldClockFace(std::string_view zone, std::chrono::system_clock::time_point now, bool hour24);
  // "New York" of "America/New_York".
  [[nodiscard]] std::string zoneCity(std::string_view zone);

  struct ZoneChoice {
    std::string zone;
    // "New York (America)".
    std::string label;
  };
  // The places of the time zone database, by city.
  [[nodiscard]] const std::vector<ZoneChoice>& zoneChoices();

} // namespace desktop_cards
