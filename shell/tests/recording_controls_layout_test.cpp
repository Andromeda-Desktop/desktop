// The controls of a recording never stand on what is recorded, and stay on the screen.
#include "capture/recording_controls_layout.h"

#include <cstdio>
#include <cstdlib>
#include <optional>
#include <print>
#include <random>
#include <string>

using recording::ControlsRoom;

namespace {

  constexpr LogicalRect kScreen{.x = 1920, .y = 0, .width = 1920, .height = 1080};

  void check(bool ok, const std::string& what) {
    if (!ok) {
      std::println(stderr, "recording_controls_layout_test: {}", what);
      std::exit(1);
    }
  }

  ControlsRoom room(LogicalRect recorded, bool avoid = true) {
    return {.screen = kScreen, .recorded = recorded, .avoid = avoid, .width = 368, .height = 56, .gap = 12};
  }

  bool overlap(const LogicalRect& a, const LogicalRect& b) {
    return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height;
  }

  bool inside(const LogicalRect& a, const LogicalRect& b) {
    return a.x >= b.x && a.y >= b.y && a.x + a.width <= b.x + b.width && a.y + a.height <= b.y + b.height;
  }

} // namespace

int main() {
  const auto under = recording::placeControls(room({.x = 2100, .y = 200, .width = 800, .height = 500}));
  check(under.has_value() && under->x == 2100 + (800 - 368) / 2 && under->y == 712, "not centred under the area");

  const auto over = recording::placeControls(room({.x = 2100, .y = 200, .width = 800, .height = 880}));
  check(over.has_value() && over->y == 200 - 12 - 56, "not over an area that ends at the bottom");

  const auto beside = recording::placeControls(room({.x = 1920, .y = 0, .width = 800, .height = 1080}));
  check(beside.has_value() && beside->x == 1920 + 800 + 12, "not beside an area of full height");
  const auto left = recording::placeControls(room({.x = 1920 + 900, .y = 0, .width = 1020, .height = 1080}));
  check(left.has_value() && left->x + left->width == 1920 + 900 - 12, "not left of an area at the right edge");

  check(!recording::placeControls(room(kScreen)).has_value(), "controls in the video of a whole screen");
  const auto shown = recording::placeControls(room(kScreen, false));
  check(shown.has_value() && inside(*shown, kScreen), "no controls where the video leaves them out");

  // Any area on the screen: on the screen, off the area, or not at all.
  std::mt19937 random(7);
  int placed = 0;
  for (int i = 0; i < 20000; ++i) {
    LogicalRect area;
    area.width = std::uniform_int_distribution(2, kScreen.width)(random);
    area.height = std::uniform_int_distribution(2, kScreen.height)(random);
    area.x = kScreen.x + std::uniform_int_distribution(0, kScreen.width - area.width)(random);
    area.y = kScreen.y + std::uniform_int_distribution(0, kScreen.height - area.height)(random);
    const auto place = recording::placeControls(room(area));
    if (place.has_value()) {
      ++placed;
      check(inside(*place, kScreen), "controls off the screen");
      check(!overlap(*place, recording::grow(area, 3)), "controls on the area");
    }
  }
  check(placed > 19000, "controls missing for " + std::to_string(20000 - placed) + " areas");

  using namespace std::chrono_literals;
  check(recording::clockText(0ns) == "0:00", "0");
  check(recording::clockText(42900ms) == "0:42", "42.9 s");
  check(recording::clockText(725s) == "12:05", "12:05");
  check(recording::clockText(3723s) == "1:02:03", "1:02:03");
  check(recording::clockText(-1s) == "0:00", "before the start");
}
