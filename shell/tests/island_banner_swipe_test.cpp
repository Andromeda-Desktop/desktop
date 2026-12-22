#include "shell/drag_speed.h"
#include "shell/live_activity/island_banner_swipe.h"
#include "tests/test_check.h"

#include <chrono>
#include <cmath>

namespace {

  using enum BannerSwipeAxis;

  void testSlopThenAxisStays() {
    TEST_CHECK(bannerSwipeAxis(Undecided, 5.0F, -6.0F) == Undecided);
    TEST_CHECK(bannerSwipeAxis(Undecided, 12.0F, 3.0F) == Horizontal);
    TEST_CHECK(bannerSwipeAxis(Undecided, 2.0F, -12.0F) == Vertical);
    TEST_CHECK(bannerSwipeAxis(Horizontal, 0.0F, -80.0F) == Horizontal);
  }

  void testSwipeRightFollowsAndDismisses() {
    const float limit = 700.0F;
    TEST_CHECK(bannerSwipeOffset(120.0F, limit) == 120.0F);
    TEST_CHECK(bannerSwipeOffset(900.0F, limit) == limit);
    TEST_CHECK(std::abs(bannerSwipeOffset(-100.0F, limit) + 30.0F) < 1e-3F);
    // Past half the travel at rest, or a slow drag that a flick carries past it.
    TEST_CHECK(bannerSwipeDismisses(400.0F, 0.0F, limit));
    TEST_CHECK(!bannerSwipeDismisses(120.0F, 0.0F, limit));
    TEST_CHECK(bannerSwipeDismisses(60.0F, 0.6F, limit));
    TEST_CHECK(!bannerSwipeDismisses(300.0F, -1.0F, limit));
  }

  void testSwipeUpDismissesAndDownRubberBands() {
    const float limit = -90.0F;
    TEST_CHECK(bannerSwipeOffset(-40.0F, limit) == -40.0F);
    TEST_CHECK(bannerSwipeOffset(-200.0F, limit) == limit);
    TEST_CHECK(std::abs(bannerSwipeOffset(50.0F, limit) - 15.0F) < 1e-3F);
    TEST_CHECK(bannerSwipeDismisses(-50.0F, 0.0F, limit));
    TEST_CHECK(!bannerSwipeDismisses(-20.0F, 0.0F, limit));
    TEST_CHECK(!bannerSwipeDismisses(10.0F, 0.0F, limit));
  }

  void testCaughtCardStaysUnderTheHand() {
    for (const float limit : {700.0F, -90.0F}) {
      for (const float offset : {-24.0F, 0.0F, 24.0F}) {
        TEST_CHECK(std::abs(bannerSwipeOffset(bannerSwipeTravel(offset, limit), limit) - offset) < 1e-3F);
      }
    }
  }

  void testReleaseSpeedIsTheTrendOfTheLast100Ms() {
    using std::chrono::milliseconds;
    const DragSpeed::Time start{};
    DragSpeed speed;
    TEST_CHECK(speed.at(start) == 0.0F);
    // 1 px per ms, with the last pair of samples out of step.
    for (int t = 0; t <= 200; t += 10) {
      speed.push(static_cast<float>(t == 190 ? t + 6 : t), start + milliseconds(t));
    }
    TEST_CHECK(std::abs(speed.at(start + milliseconds(200)) - 1.0F) < 0.05F);
    // A card held still has no speed left.
    TEST_CHECK(speed.at(start + milliseconds(320)) == 0.0F);
  }

} // namespace

int main() {
  testCaughtCardStaysUnderTheHand();
  testReleaseSpeedIsTheTrendOfTheLast100Ms();
  testSlopThenAxisStays();
  testSwipeRightFollowsAndDismisses();
  testSwipeUpDismissesAndDownRubberBands();
  return 0;
}
