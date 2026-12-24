#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

// Which resting things take the places of a full-width bar. Their order never changes, so a thing that comes or goes
// moves as little as possible; when there are more things than places, the least useful one stays out.
namespace live_rest {

  enum class Rest : std::uint8_t { Left, Weather, Event, Focus };

  struct Have {
    bool left = false;
    bool weather = false;
    bool event = false;
    bool eventAtHand = false; // it starts within the hour or has just begun
    bool focusOn = false;     // a Focus runs; without one its place offers one
  };

  [[nodiscard]] inline std::vector<Rest> plan(std::size_t places, const Have& have) {
    const auto weight = [&have](Rest rest) {
      switch (rest) {
      case Rest::Left: return 3;
      case Rest::Weather: return 2;
      case Rest::Event: return have.eventAtHand ? 5 : 1;
      case Rest::Focus: return have.focusOn ? 4 : 0;
      }
      return 0;
    };
    std::vector<Rest> out;
    if (have.left) {
      out.push_back(Rest::Left);
    }
    if (have.weather) {
      out.push_back(Rest::Weather);
    }
    if (have.event) {
      out.push_back(Rest::Event);
    }
    out.push_back(Rest::Focus);
    while (out.size() > places) {
      out.erase(std::ranges::min_element(out, {}, weight));
    }
    return out;
  }

} // namespace live_rest
