#include "ui/controls/multi_click.h"
#include "tests/test_main.h"

#include <print>

namespace {
  bool expect(bool condition, const char* message) {
    if (!condition) {
      std::println(stderr, "multi_click_test: {}", message);
    }
    return condition;
  }
} // namespace

TEST_MAIN(multi_click) {
  bool ok = true;
  MultiClick clicks;
  ok &= expect(clicks.press(100, 10, 10) == 1 && clicks.press(290, 15, 11) == 2 && clicks.press(480, 20, 12) == 3
                   && clicks.press(500, 20, 12) == 1,
               "a triple click follows the hand's drift, then a fresh sequence starts");
  ok &= expect(clicks.press(901, 20, 12) == 1 && clicks.press(920, 29, 12) == 1 && clicks.press(940, 31, 12) == 2,
               "a pause or distance breaks a click sequence");
  clicks.reset();
  ok &= expect(clicks.press(0xfffffff0U, 30, 10) == 1 && clicks.press(32, 30, 10) == 2, "event times wrap");
  return ok ? 0 : 1;
}
