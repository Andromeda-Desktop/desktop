#include "shell/island/island_lane_layout.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <vector>

namespace {

  constexpr float kCap = 56.0F;

  void testPillIsBarWideAtAnyScale() {
    // A 32 px bar at scale 1 and the same bar at 1.5 (48 logical px) both give a 32 layout px pill.
    TEST_CHECK(island_lane::pillWidth(32.0F, 1.0F, kCap) == 32.0F);
    TEST_CHECK(island_lane::pillWidth(48.0F, 1.5F, kCap) == 32.0F);
    TEST_CHECK(island_lane::pillWidth(40.0F, 1.0F, kCap) == 40.0F);
  }

  void testPillHugsItsContent() {
    // Caption first, count last: 12 at both text ends.
    const auto idle = island_lane::pillLength(70.0F, true, true);
    TEST_CHECK(idle.height == 94.0F && idle.padTop == 12.0F);
    // Art first, bars last: 8 at both symbol ends.
    const auto media = island_lane::pillLength(46.0F, false, false);
    TEST_CHECK(media.height == 62.0F && media.padTop == 8.0F);
    // Phone glyph first, the stacked time last.
    const auto call = island_lane::pillLength(48.0F, false, true);
    TEST_CHECK(call.height == 68.0F && call.padTop == 8.0F);
  }

  void testPillIsCentredInTheLane() {
    const float w = island_lane::surfaceWidth(10.0F, 32.0F, 360.0F);
    TEST_CHECK(w == 410.0F);
    const auto left = island_lane::pill(w, 280.0F, 10.0F, 32.0F, 62.0F, false);
    TEST_CHECK(left.x == 10.0F && left.w == 32.0F && left.h == 62.0F);
    TEST_CHECK(left.y + left.h * 0.5F == 140.0F);
    const auto right = island_lane::pill(w, 280.0F, 10.0F, 32.0F, 62.0F, true);
    TEST_CHECK(right.x + right.w == w - 10.0F && right.y == left.y);
  }

  void testCardGrowsSidewaysTopEdgesEqual() {
    const auto pill = island_lane::pill(410.0F, 280.0F, 10.0F, 32.0F, 62.0F, false);
    const auto card = island_lane::card(pill, 280.0F, 360.0F, 136.0F, false);
    TEST_CHECK(card.x == pill.x + pill.w + 8.0F && card.y == pill.y);
    const auto rightPill = island_lane::pill(410.0F, 280.0F, 10.0F, 32.0F, 62.0F, true);
    const auto rightCard = island_lane::card(rightPill, 280.0F, 360.0F, 136.0F, true);
    TEST_CHECK(rightCard.x + rightCard.w == rightPill.x - 8.0F && rightCard.y == rightPill.y);
    TEST_CHECK(rightCard.x >= 0.0F);
  }

  void testHoverBridgeOnlySpansVisibleGapAndRows() {
    for (const bool right : {false, true}) {
      const island_lane::Box pill{92.0F, 20.0F, 30.0F, 40.0F};
      const auto card = island_lane::card(pill, 180.0F, 60.0F, 80.0F, right);
      TEST_CHECK(island_lane::hoverBridge(pill, pill, right ? island_lane::Opens::Left : island_lane::Opens::Right).w == 0.0F);
      const float x = right ? pill.x - 60.0F - 3.0F : pill.x + pill.w + 3.0F;
      const island_lane::Box moving{x, 32.0F, 60.0F, 12.0F};
      const auto partial = island_lane::hoverBridge(pill, moving, right ? island_lane::Opens::Left : island_lane::Opens::Right);
      TEST_CHECK(partial.w == 3.0F && partial.y == 32.0F && partial.h == 12.0F);
      for (const float scale : {1.0F, 1.25F, 1.5F}) {
        const auto a = island_lane::inputPixels(pill, scale);
        const auto b = island_lane::inputPixels(moving, scale);
        const auto g = island_lane::inputPixels(partial, scale);
        TEST_CHECK(g.w > 0 && g.h == b.h);
        TEST_CHECK(right ? b.x + b.w == g.x && g.x + g.w == a.x
                         : a.x + a.w == g.x && g.x + g.w == b.x);
      }
      TEST_CHECK(island_lane::hoverBridge(pill, card, right ? island_lane::Opens::Left : island_lane::Opens::Right).w == island_lane::kCardGap);
    }
  }

  void testCardOpensUnderTheClockAndKeepsTheHover() {
    // The clock pill of a bar row: 160 wide, the card 336. Nothing of the row is covered, and the way down to the card
    // stays inside.
    const island_lane::Box pill{100.0F, 10.0F, 160.0F, 32.0F};
    for (const bool above : {false, true}) {
      const auto card = island_lane::dropCard(pill, 336.0F, 64.0F, above);
      TEST_CHECK(card.x + card.w * 0.5F == pill.x + pill.w * 0.5F);
      TEST_CHECK(above ? card.y + card.h == pill.y - 8.0F : card.y == pill.y + pill.h + 8.0F);
      const auto opens = above ? island_lane::Opens::Above : island_lane::Opens::Below;
      const auto bridge = island_lane::hoverBridge(pill, card, opens);
      TEST_CHECK(bridge.w == pill.w && bridge.h == 8.0F);
      TEST_CHECK(above ? bridge.y + bridge.h == pill.y : bridge.y == pill.y + pill.h);
      TEST_CHECK(island_lane::hoverBridge(pill, pill, opens).h == 0.0F);
    }
  }

  bool covers(const std::vector<island_lane::Box>& boxes, float x, float y) {
    return std::ranges::any_of(boxes, [&](const island_lane::Box& b) {
      return x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h;
    });
  }

  void testInputCoversTheTargetWhileMoving() {
    // A card growing out of a lane pill takes input at its full size while it is still small.
    for (const bool right : {false, true}) {
      const island_lane::Box pill{92.0F, 20.0F, 30.0F, 40.0F};
      const auto card = island_lane::card(pill, 180.0F, 60.0F, 80.0F, right);
      const island_lane::Box growing{right ? card.x + 50.0F : card.x, card.y, 10.0F, 20.0F};
      const auto opens = right ? island_lane::Opens::Left : island_lane::Opens::Right;
      const auto boxes = island_lane::inputBoxes(growing, card, pill, true, opens);
      TEST_CHECK(covers(boxes, card.x + card.w * 0.5F, card.y + card.h * 0.9F));
      TEST_CHECK(covers(boxes, right ? pill.x - 1.0F : pill.x + pill.w + 1.0F, pill.y + 1.0F));
      TEST_CHECK(island_lane::inputBoxes(growing, card, pill, false, opens).size() == 1);
    }
    // A collapse whose spring overshoots below the resting pill keeps the pill under the pointer.
    const island_lane::Box rest{100.0F, 4.0F, 120.0F, 32.0F};
    const island_lane::Box overshoot{104.0F, 5.0F, 112.0F, 30.0F};
    TEST_CHECK(covers(island_lane::inputBoxes(overshoot, rest, std::nullopt, false, island_lane::Opens::Right), 101.0F, 35.0F));
    TEST_CHECK(island_lane::inputBoxes(rest, rest, std::nullopt, false, island_lane::Opens::Right).size() == 1);
  }

  void testGapJoinsPillAndCard() {
    for (const bool right : {false, true}) {
      const auto pill = island_lane::pill(410.0F, 280.0F, 10.0F, 32.0F, 62.0F, right);
      const auto card = island_lane::card(pill, 280.0F, 360.0F, 136.0F, right);
      const auto gap = island_lane::gap(pill, right ? island_lane::Opens::Left : island_lane::Opens::Right);
      const float pillEdge = right ? pill.x : pill.x + pill.w;
      const float cardEdge = right ? card.x + card.w : card.x;
      TEST_CHECK(std::min(gap.x, gap.x + gap.w) == std::min(pillEdge, cardEdge));
      TEST_CHECK(std::max(gap.x, gap.x + gap.w) == std::max(pillEdge, cardEdge));
      TEST_CHECK(gap.y == pill.y && gap.h == pill.h);
    }
  }

  // A 1600 x 900 output at the measures of the three layouts: the calendar that opens lies on the banner's place, a
  // panel at the other end does not.
  void testBannerPlaceUnderAnOpenCard() {
    const auto place = [](const island_lane::Box& face, float scale, island_lane::Placement at) {
      at.outputW = 1600.0F;
      at.outputH = 900.0F;
      return island_lane::onOutput(face, scale, at);
    };
    const island_lane::Box face{40.0F, 8.0F, 360.0F, 64.0F};
    const auto center = place(face, 1.0F, {.surfaceW = 440.0F, .surfaceH = 280.0F, .top = 0.0F});
    TEST_CHECK(center.x == 620.0F && center.y == 8.0F && center.w == 360.0F && center.h == 64.0F);
    TEST_CHECK(island_lane::overlap(center, {640.0F, 48.0F, 320.0F, 540.0F}));   // the calendar under the clock
    TEST_CHECK(!island_lane::overlap(center, {1232.0F, 48.0F, 356.0F, 340.0F})); // Control Center at the right end
    const auto topEnd = place(face, 1.0F, {.surfaceW = 440.0F, .surfaceH = 280.0F, .top = 32.0F, .right = 4.0F});
    TEST_CHECK(topEnd.x == 1196.0F && topEnd.y == 40.0F);
    TEST_CHECK(island_lane::overlap(topEnd, {1270.0F, 40.0F, 320.0F, 540.0F}));
    TEST_CHECK(!island_lane::overlap(topEnd, {480.0F, 40.0F, 640.0F, 400.0F})); // the launcher in the middle
    const island_lane::Box low{40.0F, 208.0F, 360.0F, 64.0F};
    const auto bottomEnd = place(low, 1.0F, {.surfaceW = 440.0F, .surfaceH = 280.0F, .right = 4.0F, .bottom = 48.0F});
    TEST_CHECK(bottomEnd.y == 780.0F);
    TEST_CHECK(island_lane::overlap(bottomEnd, {1270.0F, 300.0F, 320.0F, 540.0F}));
    // A side bar's surface is centred on the height, and its content scale stretches the box.
    const auto side = place({10.0F, 20.0F, 100.0F, 50.0F}, 2.0F, {.surfaceW = 300.0F, .surfaceH = 400.0F, .left = 6.0F});
    TEST_CHECK(side.x == 26.0F && side.y == 290.0F && side.w == 200.0F && side.h == 100.0F);
    TEST_CHECK(!island_lane::overlap({0.0F, 0.0F, 10.0F, 10.0F}, {10.0F, 0.0F, 10.0F, 10.0F})); // edges that touch
  }

} // namespace

TEST_MAIN(island_lane_layout) {
  testBannerPlaceUnderAnOpenCard();
  testPillIsBarWideAtAnyScale();
  testPillHugsItsContent();
  testPillIsCentredInTheLane();
  testCardGrowsSidewaysTopEdgesEqual();
  testGapJoinsPillAndCard();
  testHoverBridgeOnlySpansVisibleGapAndRows();
  testCardOpensUnderTheClockAndKeepsTheHover();
  testInputCoversTheTargetWhileMoving();
  return 0;
}
