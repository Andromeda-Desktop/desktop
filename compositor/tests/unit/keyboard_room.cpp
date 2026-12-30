#include "layout/keyboard_room.h"

#include "check.h"

#include <optional>

using andromeda::KeyboardRoom;
using Sides = KeyboardRoom::Sides;

namespace {

  constexpr wlr_box kScreen{.x = 0, .y = 30, .width = 2240, .height = 1370};

  KeyboardRoom keyboard(int x, int y, int width = 1134, int height = 342) {
    return KeyboardRoom({.x = x, .y = y, .width = width, .height = height});
  }

  bool same(const wlr_box& a, const wlr_box& b) {
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
  }

} // namespace

ANDROMEDA_TEST(noKeyboardTakesNothing) {
  CHECK(KeyboardRoom().empty());
  CHECK(KeyboardRoom().grown(8).empty());
  CHECK(same(KeyboardRoom().beside(kScreen), kScreen));
}

ANDROMEDA_TEST(aWindowBesideTheKeyboardKeepsItsBox) {
  const wlr_box left{.x = 0, .y = 30, .width = 1000, .height = 1370};
  CHECK(same(keyboard(1000, 1058).beside(left), left));
}

ANDROMEDA_TEST(atTheBottomAWindowEndsAboveIt) { CHECK(same(keyboard(553, 1058).beside(kScreen), {0, 30, 2240, 1028})); }

ANDROMEDA_TEST(atTheTopAWindowStartsBelowIt) { CHECK(same(keyboard(553, 30).beside(kScreen), {0, 372, 2240, 1028})); }

ANDROMEDA_TEST(aNarrowKeyboardAtASideTakesOnlyThatSide) {
  CHECK(same(keyboard(1688, 500, 552, 342).beside(kScreen), {0, 30, 1688, 1370}));
  CHECK(same(keyboard(0, 500, 552, 342).beside(kScreen), {552, 30, 1688, 1370}));
}

ANDROMEDA_TEST(inACornerTheLargerPartIsKept) {
  CHECK(same(keyboard(1688, 1058, 552, 342).beside(kScreen), {0, 30, 1688, 1370}));
  CHECK(same(keyboard(1106, 1058).beside(kScreen), {0, 30, 2240, 1028}));
}

ANDROMEDA_TEST(inTheMiddleItFloatsOverTheWindow) {
  CHECK(!keyboard(553, 529).part(kScreen).has_value());
  CHECK(same(keyboard(553, 529).beside(kScreen), kScreen));
}

ANDROMEDA_TEST(anEdgeMayCostMoreThanHalf) {
  // Half the height of a small screen.
  const wlr_box small{.x = 0, .y = 34, .width = 1280, .height = 686};
  CHECK(same(keyboard(132, 344, 1016, 376).beside(small), {0, 34, 1280, 310}));
  // The same keyboard a little higher leaves too little above and below.
  CHECK(!keyboard(132, 300, 1016, 376).part(small).has_value());
}

ANDROMEDA_TEST(aStripThatScrollsGivesUpOnlyItsHeight) {
  const KeyboardRoom side = keyboard(1688, 500, 552, 342);
  CHECK(!side.part(kScreen, Sides::AboveBelow).has_value());
  CHECK(same(keyboard(1688, 1058, 552, 342).beside(kScreen, Sides::AboveBelow), {0, 30, 2240, 1028}));
  CHECK(same(keyboard(1688, 1058, 552, 342).beside(kScreen, Sides::LeftRight), {0, 30, 1688, 1370}));
}

ANDROMEDA_TEST(aGapIsKeptOnEverySide) {
  CHECK(same(keyboard(100, 200, 300, 400).grown(8).taken(), {92, 192, 316, 416}));
}

int main() { return RUN_TESTS(); }
