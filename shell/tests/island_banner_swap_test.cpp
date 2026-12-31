#include "shell/island/island_banner_swap.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

namespace {

  void testNewBannerWaitsForTheOldTextToLeave() {
    IslandBannerSwap swap;
    TEST_CHECK(swap.show(1, true).fill);
    TEST_CHECK(swap.text() == 1.0F);
    const auto step = swap.show(2, true);
    TEST_CHECK(!step.fill && step.start);
    TEST_CHECK(swap.drawn() == 1);
    TEST_CHECK(!swap.travel(0.1F, 2));
    TEST_CHECK(swap.text() > 0.0F && swap.text() < 1.0F);
    TEST_CHECK(swap.travel(Tokens::motionFaceGate, 2));
    TEST_CHECK(swap.drawn() == 2 && swap.text() == 0.0F);
    TEST_CHECK(!swap.travel(1.0F, 2));
    TEST_CHECK(swap.text() == 1.0F);
    swap.done();
    TEST_CHECK(swap.show(2, true).fill);
    TEST_CHECK(swap.text() == 1.0F);
  }

  void testNewestOfABurstArrives() {
    IslandBannerSwap swap;
    (void)swap.show(1, true);
    (void)swap.show(2, true);
    (void)swap.travel(0.1F, 2);
    const auto third = swap.show(3, true);
    TEST_CHECK(!third.fill && !third.start);
    TEST_CHECK(swap.travel(0.6F, 3));
    TEST_CHECK(swap.drawn() == 3);
  }

  void testReturningBannerTurnsAroundWithoutAJump() {
    IslandBannerSwap swap;
    (void)swap.show(1, true);
    (void)swap.show(2, true);
    (void)swap.travel(0.1F, 2);
    const float shown = swap.text();
    const auto back = swap.show(1, true);
    TEST_CHECK(back.fill && back.start);
    TEST_CHECK(!swap.travel(0.0F, 1));
    TEST_CHECK(swap.text() == shown);
    TEST_CHECK(!swap.travel(1.0F, 1));
    TEST_CHECK(swap.text() == 1.0F && swap.drawn() == 1);
  }

  void testNoBannerLeftLeavesTheCardEmpty() {
    IslandBannerSwap swap;
    (void)swap.show(1, true);
    (void)swap.show(2, true);
    TEST_CHECK(!swap.travel(1.0F, 0));
    TEST_CHECK(swap.text() == 0.0F);
    swap.done();
    TEST_CHECK(swap.text() == 0.0F);
    TEST_CHECK(swap.show(3, true).fill);
    TEST_CHECK(swap.text() == 1.0F && swap.drawn() == 3);
  }

  void testUnseenCardFillsAtOnce() {
    IslandBannerSwap swap;
    (void)swap.show(1, true);
    const auto step = swap.show(2, false);
    TEST_CHECK(step.fill && !step.start);
    TEST_CHECK(swap.drawn() == 2 && swap.text() == 1.0F);
  }

} // namespace

TEST_MAIN(island_banner_swap) {
  testNewBannerWaitsForTheOldTextToLeave();
  testNewestOfABurstArrives();
  testReturningBannerTurnsAroundWithoutAJump();
  testNoBannerLeftLeavesTheCardEmpty();
  testUnseenCardFillsAtOnce();
  return 0;
}
