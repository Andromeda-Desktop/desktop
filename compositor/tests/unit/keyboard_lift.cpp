#include "assist/keyboard_lift_rule.h"

#include "check.h"

#include <optional>

using andromeda::KeyboardLiftRule;

namespace {

  const int kWindow = 0;
  const int kOther = 0;

  // A case 500 wide and 300 high at the bottom middle of a 1280x720 screen.
  constexpr wlr_box kCase{.x = 390, .y = 420, .width = 500, .height = 300};

  // A cursor 16 high whose top is at y, inside the case's columns.
  wlr_box caret(int y, int x = 600) { return {.x = x, .y = y, .width = 0, .height = 16}; }

} // namespace

ANDROMEDA_TEST(aCursorWellAboveTheCaseNeedsNoLift) {
  CHECK_EQ(KeyboardLiftRule::needed(caret(420 - 16 - KeyboardLiftRule::kGap), kCase), 0);
}

ANDROMEDA_TEST(aWindowGoesUpByJustWhatTheCursorNeeds) {
  CHECK_EQ(KeyboardLiftRule::needed(caret(420 - 16 - KeyboardLiftRule::kGap + 1), kCase), 1);
  CHECK_EQ(KeyboardLiftRule::needed(caret(600), kCase), 600 + 16 + KeyboardLiftRule::kGap - 420);
}

ANDROMEDA_TEST(aWindowGoesUpAtMostByTheHeightOfTheCase) {
  CHECK_EQ(KeyboardLiftRule::needed(caret(710), kCase), 300);
}

ANDROMEDA_TEST(aCursorBesideTheCaseStaysWhereItIs) {
  CHECK_EQ(KeyboardLiftRule::needed(caret(600, 389), kCase), 0);
  CHECK_EQ(KeyboardLiftRule::needed(caret(600, 890), kCase), 0);
  CHECK(KeyboardLiftRule::needed(caret(600, 390), kCase) > 0);
  CHECK(KeyboardLiftRule::needed(caret(600, 889), kCase) > 0);
}

ANDROMEDA_TEST(aCursorBelowAFloatingCaseIsNotCovered) {
  const wlr_box high{.x = 390, .y = 100, .width = 500, .height = 300};
  CHECK_EQ(KeyboardLiftRule::needed(caret(400), high), 0);
}

ANDROMEDA_TEST(aCursorWithNoPlaceAboveTheCaseGoesBelowIt) {
  const wlr_box screen{.x = 0, .y = 30, .width = 1280, .height = 690};
  const wlr_box high{.x = 390, .y = 38, .width = 500, .height = 300};
  CHECK_EQ(KeyboardLiftRule::needed(caret(200), high, screen), -(338 + KeyboardLiftRule::kGap - 200));
  // At the bottom it goes up, as without a screen to fit in.
  CHECK_EQ(KeyboardLiftRule::needed(caret(600), kCase, screen), KeyboardLiftRule::needed(caret(600), kCase));

  KeyboardLiftRule rule;
  const int lowered = rule.lift(&kWindow, caret(200), high, 1000, screen);
  CHECK(lowered < 0);
  CHECK_EQ(rule.lift(&kWindow, std::nullopt, high, 2000, screen), lowered);
  CHECK_EQ(rule.lift(&kWindow, std::nullopt, high, 2000 + KeyboardLiftRule::kFieldGapMs, screen), 0);
}

ANDROMEDA_TEST(aMoveBetweenTwoFieldsKeepsTheWindowUp) {
  KeyboardLiftRule rule;
  const int lifted = rule.lift(&kWindow, caret(600), kCase, 1000);
  CHECK(lifted > 0);
  CHECK(!rule.wake().has_value());

  CHECK_EQ(rule.lift(&kWindow, std::nullopt, kCase, 2000), lifted);
  CHECK(rule.wake() == std::optional<std::uint64_t>(2000 + KeyboardLiftRule::kFieldGapMs));
  CHECK_EQ(rule.lift(&kWindow, std::nullopt, kCase, 2000 + KeyboardLiftRule::kFieldGapMs - 1), lifted);
  CHECK_EQ(rule.lift(&kWindow, std::nullopt, kCase, 2000 + KeyboardLiftRule::kFieldGapMs), 0);
  CHECK(!rule.wake().has_value());
}

ANDROMEDA_TEST(anotherWindowDoesNotTakeOverTheLift) {
  KeyboardLiftRule rule;
  CHECK(rule.lift(&kWindow, caret(600), kCase, 1000) > 0);
  CHECK_EQ(rule.lift(&kOther, std::nullopt, kCase, 1010), 0);
}

ANDROMEDA_TEST(aFieldThatNeverSaysWhereItsCursorIsLiftsNothing) {
  KeyboardLiftRule rule;
  CHECK_EQ(rule.lift(&kWindow, std::nullopt, kCase, 1000), 0);
  CHECK(!rule.wake().has_value());
}

int main() { return RUN_TESTS(); }
