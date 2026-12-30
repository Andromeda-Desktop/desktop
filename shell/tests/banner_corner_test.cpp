#include "shell/island/banner_corner.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <vector>

namespace {

  using namespace banner_corner;

  constexpr Size kOutput{1536.0F, 864.0F};
  constexpr Size kCard{360.0F, 168.0F};
  constexpr float kGap = 8.0F;
  constexpr Place kBottom{.edge = 48.0F, .end = 8.0F, .bottom = true};
  constexpr Place kTop{.edge = 48.0F, .end = 8.0F, .bottom = false};

  // A dock of this width in the middle of its edge, 48 in from it and 64 deep.
  Taken dock(Edge edge, float length) {
    switch (edge) {
    case Edge::Top: return {.rect = {(kOutput.w - length) * 0.5F, 48.0F, length, 64.0F}, .edge = edge};
    case Edge::Bottom: return {.rect = {(kOutput.w - length) * 0.5F, kOutput.h - 48.0F - 64.0F, length, 64.0F}, .edge = edge};
    case Edge::End: break;
    }
    return {.rect = {kOutput.w - 8.0F - 64.0F, (kOutput.h - length) * 0.5F, 64.0F, length}, .edge = Edge::End};
  }

  bool free(const Place& at, const std::vector<Taken>& taken) {
    for (const Taken& t : taken) {
      if (covers(rectAt(at, kCard, kOutput), t.rect, kGap)) {
        return false;
      }
    }
    return true;
  }

  void testAnEmptyCornerIsTheCorner() {
    TEST_CHECK(clearOf(kTop, kCard, kOutput, kGap, {}) == kTop);
    const Rect top = rectAt(kTop, kCard, kOutput);
    TEST_CHECK(top.x + top.w == kOutput.w - 8.0F && top.y == 48.0F);
    const Rect bottom = rectAt(kBottom, kCard, kOutput);
    TEST_CHECK(bottom.x + bottom.w == kOutput.w - 8.0F && bottom.y + bottom.h == kOutput.h - 48.0F);
  }

  void testAShortDockLeavesTheCornerFree() {
    TEST_CHECK(clearOf(kBottom, kCard, kOutput, kGap, std::vector{dock(Edge::Bottom, 600.0F)}) == kBottom);
    TEST_CHECK(clearOf(kTop, kCard, kOutput, kGap, std::vector{dock(Edge::End, 300.0F)}) == kTop);
  }

  void testAWideDockIsPassed() {
    const std::vector wide{dock(Edge::Bottom, 900.0F)};
    const Place at = clearOf(kBottom, kCard, kOutput, kGap, wide);
    TEST_CHECK(at.end == kBottom.end && at.edge == 48.0F + 64.0F + kGap && free(at, wide));
    // On the other edge it is not in the way.
    TEST_CHECK(clearOf(kTop, kCard, kOutput, kGap, wide) == kTop);
    const std::vector top{dock(Edge::Top, 900.0F)};
    TEST_CHECK(clearOf(kTop, kCard, kOutput, kGap, top).edge == 48.0F + 64.0F + kGap);
  }

  void testATallDockAtTheEndIsPassedSideways() {
    const std::vector tall{dock(Edge::End, 700.0F)};
    const Place at = clearOf(kTop, kCard, kOutput, kGap, tall);
    TEST_CHECK(at.edge == kTop.edge && at.end == 8.0F + 64.0F + kGap && free(at, tall));
  }

  void testThePreviewStandsOnTheDockAndTheBannerOnBoth() {
    // In either order: past the dock the card meets the preview, which stands on it.
    const Taken preview{.rect = {kOutput.w - 300.0F, kOutput.h - 330.0F, 284.0F, 200.0F}, .edge = Edge::Bottom, .passing = true};
    for (const auto& taken : {std::vector{dock(Edge::Bottom, 900.0F), preview}, std::vector{preview, dock(Edge::Bottom, 900.0F)}}) {
      const Place at = clearOf(kBottom, kCard, kOutput, kGap, taken);
      TEST_CHECK(at.edge == 330.0F + kGap && free(at, taken));
    }
    // A top corner never meets the preview.
    TEST_CHECK(clearOf(kTop, kCard, kOutput, kGap, std::vector{preview}) == kTop);
  }

  void testAScreenWithoutRoomKeepsTheCorner() {
    const Size small{800.0F, 320.0F};
    const Taken preview{.rect = {500.0F, 80.0F, 284.0F, 200.0F}, .edge = Edge::Bottom, .passing = true};
    TEST_CHECK(clearOf(kBottom, kCard, small, kGap, std::vector{preview}) == kBottom);
  }

  void testNothingShownTakesNoRoom() {
    TEST_CHECK(clearOf(kBottom, kCard, kOutput, kGap, std::vector{Taken{}}) == kBottom);
  }

} // namespace

TEST_MAIN(banner_corner) {
  testAnEmptyCornerIsTheCorner();
  testAShortDockLeavesTheCornerFree();
  testAWideDockIsPassed();
  testATallDockAtTheEndIsPassedSideways();
  testThePreviewStandsOnTheDockAndTheBannerOnBoth();
  testAScreenWithoutRoomKeepsTheCorner();
  testNothingShownTakesNoRoom();
  return 0;
}
