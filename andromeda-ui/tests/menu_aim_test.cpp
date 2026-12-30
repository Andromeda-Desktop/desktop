#include "tests/test_main.h"
#include "ui/controls/menu_aim.h"

#include <cstdio>

namespace {
  int g_failures = 0;

  void check(bool ok, const char* what) {
    if (!ok) {
      ++g_failures;
      std::fprintf(stderr, "FAIL %s\n", what);
    }
  }
} // namespace

TEST_MAIN(menu_aim) {
  using menu_aim::towards;
  constexpr float kSlack = 8.0F;
  constexpr menu_aim::Point from{100.0F, 100.0F};
  constexpr menu_aim::Target right{.left = 240.0F, .top = 96.0F, .right = 420.0F, .bottom = 400.0F};
  constexpr menu_aim::Target left{.left = -220.0F, .top = -200.0F, .right = -40.0F, .bottom = 104.0F};

  check(towards(from, {170.0F, 180.0F}, right, kSlack), "a slant towards a lower item stays with the submenu");
  check(towards(from, {170.0F, 96.0F}, right, kSlack), "a level move with a small wobble stays");
  check(towards(from, {30.0F, 20.0F}, left, kSlack), "a slant towards a submenu on the left stays");
  check(!towards(from, {102.0F, 160.0F}, right, kSlack), "straight down goes to the rows below");
  check(!towards(from, {102.0F, 60.0F}, right, kSlack), "straight up goes to the rows above");
  check(!towards(from, {40.0F, 110.0F}, right, kSlack), "away from the submenu lets it go");
  check(!towards(from, {230.0F, 20.0F}, right, kSlack), "past the submenu's top lets it go");
  return g_failures == 0 ? 0 : 1;
}
