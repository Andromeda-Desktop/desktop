// The resting places of a full-width bar: a fixed order, the least useful thing left out first.

#include "shell/live_activity/live_rest_plan.h"
#include "tests/test_main.h"

#include <cstdlib>
#include <print>

namespace {

  using live_rest::Rest;

  void expect(bool condition, const char* what) {
    if (!condition) {
      std::println(stderr, "live_rest_plan: FAIL: {}", what);
      std::exit(1);
    }
  }

} // namespace

TEST_MAIN(live_rest_plan) {
  using live_rest::plan;
  using Out = std::vector<Rest>;
  const live_rest::Have all{.left = true, .weather = true, .event = true};
  expect(plan(4, all) == Out{Rest::Left, Rest::Weather, Rest::Event, Rest::Focus}, "four places show all four");
  expect(plan(3, all) == Out{Rest::Left, Rest::Weather, Rest::Event}, "the offer of a Focus goes first");
  expect(plan(2, all) == Out{Rest::Left, Rest::Weather}, "a distant event goes next");
  expect(plan(1, all) == Out{Rest::Left}, "one place says what the user left");
  auto near = all;
  near.eventAtHand = true;
  expect(plan(2, near) == Out{Rest::Left, Rest::Event}, "an event at hand goes before the weather");
  expect(plan(1, near) == Out{Rest::Event}, "and before what the user left");
  auto focus = all;
  focus.focusOn = true;
  expect(plan(3, focus) == Out{Rest::Left, Rest::Weather, Rest::Focus}, "a running Focus keeps its place");
  expect(plan(3, {.left = true}) == Out{Rest::Left, Rest::Focus}, "a place with nothing to say stays empty");
  expect(plan(2, {}) == Out{Rest::Focus}, "a new desktop offers a Focus");
  expect(plan(0, all).empty(), "no places, nothing");
  std::println("live_rest_plan: ok");
  return 0;
}
