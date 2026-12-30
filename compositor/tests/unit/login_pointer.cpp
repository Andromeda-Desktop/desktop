#include "output/login_pointer.h"

#include "check.h"

#include <limits>

using andromeda::LoginPointer;
using andromeda::loginPointerPlace;
using andromeda::LoginPointerPlace;

namespace {

  constexpr int kHotspotX = 4;
  constexpr int kHotspotY = 2;

  LoginPointer at(int x, int y) {
    return {.plane = {.x = x, .y = y, .width = 64, .height = 64}, .modeWidth = 1920, .modeHeight = 1080};
  }

  void checkPlace(const std::optional<LoginPointerPlace>& place, double x, double y, bool inside = true) {
    CHECK(place.has_value());
    if (place.has_value()) {
      CHECK_EQ(place->x, x);
      CHECK_EQ(place->y, y);
      CHECK_EQ(place->inside, inside);
    }
  }

} // namespace

ANDROMEDA_TEST(theHotSpotIsThePlace) {
  checkPlace(loginPointerPlace(at(800, 600), kHotspotX, kHotspotY, 1.0, WL_OUTPUT_TRANSFORM_NORMAL), 804, 602);
}

ANDROMEDA_TEST(aCornerOutsideTheScreenIsAValidPlace) {
  checkPlace(loginPointerPlace(at(-4, -2), kHotspotX, kHotspotY, 1.0, WL_OUTPUT_TRANSFORM_NORMAL), 0, 0);
  checkPlace(loginPointerPlace(at(1915, 1077), kHotspotX, kHotspotY, 1.0, WL_OUTPUT_TRANSFORM_NORMAL), 1919, 1079);
}

ANDROMEDA_TEST(aHotSpotBesideTheScreenIsClampedAndSaysSo) {
  checkPlace(loginPointerPlace(at(-40, 600), kHotspotX, kHotspotY, 1.0, WL_OUTPUT_TRANSFORM_NORMAL), 0, 602, false);
}

ANDROMEDA_TEST(theSessionsScaleTurnsPixelsIntoItsCoordinates) {
  checkPlace(loginPointerPlace(at(796, 598), kHotspotX, kHotspotY, 2.0, WL_OUTPUT_TRANSFORM_NORMAL), 400, 300);
}

ANDROMEDA_TEST(aTurnedScreenTurnsThePlace) {
  // A quarter turn: the mode's bottom left corner is the top left one of what the user sees.
  checkPlace(loginPointerPlace(at(0, 1080 - 64), kHotspotX, kHotspotY, 1.0, WL_OUTPUT_TRANSFORM_90), 4, 2);
  checkPlace(loginPointerPlace(at(1920 - 64, 0), kHotspotX, kHotspotY, 1.0, WL_OUTPUT_TRANSFORM_90), 1020, 1858);
  checkPlace(loginPointerPlace(at(1920 - 64, 1080 - 64), kHotspotX, kHotspotY, 1.0, WL_OUTPUT_TRANSFORM_180), 4, 2);
}

ANDROMEDA_TEST(aPlaneThatIsNoPointerOnTheScreenHasNoPlace) {
  constexpr auto kNormal = WL_OUTPUT_TRANSFORM_NORMAL;
  CHECK(!loginPointerPlace({}, 0, 0, 1.0, kNormal).has_value());
  CHECK(!loginPointerPlace(at(-64, 600), kHotspotX, kHotspotY, 1.0, kNormal).has_value());
  CHECK(!loginPointerPlace(at(std::numeric_limits<int>::min(), 600), kHotspotX, kHotspotY, 1.0, kNormal).has_value());
  CHECK(!loginPointerPlace(at(1920, 600), kHotspotX, kHotspotY, 1.0, kNormal).has_value());
  CHECK(!loginPointerPlace(at(std::numeric_limits<int>::max(), 600), kHotspotX, kHotspotY, 1.0, kNormal).has_value());
  LoginPointer wide = at(0, 0);
  wide.plane.width = 1920;
  CHECK(!loginPointerPlace(wide, kHotspotX, kHotspotY, 1.0, kNormal).has_value());
  CHECK(!loginPointerPlace(at(800, 600), kHotspotX, kHotspotY, 0.0, kNormal).has_value());
  CHECK(!loginPointerPlace(at(800, 600), kHotspotX, kHotspotY, std::numeric_limits<double>::quiet_NaN(), kNormal).has_value());
}

int main() { return RUN_TESTS(); }
