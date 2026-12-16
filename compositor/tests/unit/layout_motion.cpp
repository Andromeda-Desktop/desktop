#include "layout/layout_motion.h"

#include "check.h"

#include <algorithm>
#include <optional>
#include <span>
#include <vector>

using andromeda::interpolateBox;
using andromeda::keepsSeparation;
using andromeda::MotionBox;

namespace {

  constexpr int kGap = 12;

  bool sameBox(const wlr_box& a, const wlr_box& b) {
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
  }

  // True when the interiors intersect; touching edges do not count.
  bool overlaps(const wlr_box& a, const wlr_box& b) {
    if (a.width <= 0 || a.height <= 0 || b.width <= 0 || b.height <= 0) {
      return false;
    }
    return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height;
  }

  // The largest gap separating two boxes along one axis; negative when they overlap on both.
  int separation(const wlr_box& a, const wlr_box& b) {
    return std::max({b.x - (a.x + a.width), a.x - (b.x + b.width), b.y - (a.y + a.height), a.y - (b.y + b.height)});
  }

  // Every pair of members stays disjoint, at least `minGap` apart, at every shared progress step.
  void checkDisjointThroughout(std::span<const MotionBox> members, int minGap = 0) {
    for (int step = 0; step <= 20; ++step) {
      const double progress = step * 0.05;
      for (size_t i = 0; i < members.size(); ++i) {
        for (size_t j = i + 1; j < members.size(); ++j) {
          const wlr_box a = interpolateBox(members[i].from, members[i].to, progress);
          const wlr_box b = interpolateBox(members[j].from, members[j].to, progress);
          CHECK(!overlaps(a, b));
          CHECK(separation(a, b) >= minGap);
        }
      }
    }
  }

  void checkAllKeepSeparation(std::span<const MotionBox> members) {
    for (size_t i = 0; i < members.size(); ++i) {
      for (size_t j = i + 1; j < members.size(); ++j) {
        CHECK(keepsSeparation(members[i], members[j]));
      }
    }
  }

  constexpr wlr_box kColumnA{0, 0, 400, 800};
  constexpr wlr_box kColumnB{400 + kGap, 0, 400, 800};
  constexpr wlr_box kColumnC{2 * (400 + kGap), 0, 400, 800};

} // namespace

ANDROMEDA_TEST(interpolateBoxEndpointsAreExact) {
  const wlr_box from{3, 7, 100, 50};
  const wlr_box to{-40, 12, 5, 0};
  CHECK(sameBox(interpolateBox(from, to, 0.0), from));
  CHECK(sameBox(interpolateBox(from, to, 1.0), to));
}

ANDROMEDA_TEST(interpolateBoxEdgesMoveMonotonically) {
  const wlr_box from{0, 0, 7, 7};
  const wlr_box to{100, 0, 13, 7};
  int lastLeft = from.x;
  int lastRight = from.x + from.width;
  for (int step = 1; step <= 20; ++step) {
    const wlr_box box = interpolateBox(from, to, step * 0.05);
    CHECK(box.x >= lastLeft);
    CHECK(box.x + box.width >= lastRight);
    lastLeft = box.x;
    lastRight = box.x + box.width;
  }
}

ANDROMEDA_TEST(interpolateBoxSplitsPositionFromSize) {
  const wlr_box from{0, 0, 800, 900};
  const wlr_box to{400, 500, 400, 400};
  // A resize that has finished while the move is a quarter done: the final size at a quarter of the travel.
  CHECK(sameBox(interpolateBox(from, to, 0.25, 1.0), wlr_box{100, 125, 400, 400}));
  // A move that has finished while the resize lags: the final origin with a size still on its way.
  CHECK(sameBox(interpolateBox(from, to, 1.0, 0.5), wlr_box{400, 500, 600, 650}));
  for (int step = 0; step <= 20; ++step) {
    const double progress = step * 0.05;
    CHECK(sameBox(interpolateBox(from, to, progress, progress), interpolateBox(from, to, progress)));
  }
}

ANDROMEDA_TEST(establishedColumnsStaySeparateDuringInsertionReflow) {
  const std::vector<MotionBox> peers{
      {{0, 0, 600, 800}, kColumnA},
      {{600 + kGap, 0, 600, 800}, kColumnB},
  };
  checkDisjointThroughout(peers, kGap);
  checkAllKeepSeparation(peers);
}

ANDROMEDA_TEST(establishedColumnsStaySeparateDuringClosingReflow) {
  const std::vector<MotionBox> peers{
      {kColumnA, {0, 0, 600, 800}},
      {kColumnC, {600 + kGap, 0, 600, 800}},
  };
  checkDisjointThroughout(peers, kGap);
  checkAllKeepSeparation(peers);
}

ANDROMEDA_TEST(keepsSeparationFlagsRearrangements) {
  const int rowHeight = (800 - kGap) / 2;
  // A above B becomes A left of B (expel), C shifts right to make room.
  const MotionBox a{{0, 0, 400, rowHeight}, kColumnA};
  const MotionBox b{{0, rowHeight + kGap, 400, 800 - rowHeight - kGap}, kColumnB};
  const MotionBox c{kColumnB, kColumnC};
  CHECK(!keepsSeparation(a, b));
  CHECK(keepsSeparation(b, c));
  CHECK(keepsSeparation(a, c));
}

constexpr wlr_box kViewport{0, 0, 1280, 800};

// The opener's edge on the yielder's side stays within one gap of the yielder's edge at every progress step.
void checkEdgeFollows(const MotionBox& yielder, const MotionBox& opener) {
  for (int step = 0; step <= 20; ++step) {
    const double progress = step * 0.05;
    const wlr_box y = interpolateBox(yielder.from, yielder.to, progress);
    const wlr_box o = interpolateBox(opener.from, opener.to, progress);
    CHECK(!overlaps(y, o));
    CHECK(o.x - (y.x + y.width) <= kGap);
  }
}

ANDROMEDA_TEST(splitOpenerGrowsWithTheYieldingEdge) {
  const MotionBox yielder{{0, 0, 1280, 800}, {0, 0, 634, 800}};
  const wlr_box slot{634 + kGap, 0, 634, 800};
  const std::optional<andromeda::SlideIn> slide =
      andromeda::slideInFrom(slot, std::span(&yielder, 1), kViewport);
  CHECK(slide.has_value());
  CHECK(sameBox(slide->from, {1280, 0, 0, 800}));
  CHECK(!slide->anchor.right && !slide->anchor.bottom);
  checkEdgeFollows(yielder, {slide->from, slot});
}

ANDROMEDA_TEST(splitClosingTileShrinksWithTheTakingEdge) {
  const MotionBox taker{{0, 0, 634, 800}, {0, 0, 1280, 800}};
  const wlr_box slot{634 + kGap, 0, 634, 800};
  const MotionBox reversed{taker.to, taker.from};
  const std::optional<andromeda::SlideIn> slide =
      andromeda::slideInFrom(slot, std::span(&reversed, 1), kViewport);
  CHECK(slide.has_value());
  checkEdgeFollows(taker, {slot, slide->from});
}

ANDROMEDA_TEST(scrolledOpenerEntersFromPastTheViewport) {
  const MotionBox yielder{{291, 0, 698, 800}, {-135, 0, 698, 800}};
  const wlr_box slot{574, 0, 698, 800};
  const std::optional<andromeda::SlideIn> slide =
      andromeda::slideInFrom(slot, std::span(&yielder, 1), kViewport);
  CHECK(slide.has_value());
  CHECK(sameBox(slide->from, {1280, 0, 698, 800}));
  checkDisjointThroughout(std::vector<MotionBox>{yielder, {slide->from, slot}});
}

ANDROMEDA_TEST(columnInsertedBetweenGrowsFromItsSlotNotAcrossTheStill) {
  const std::vector<MotionBox> members{
      {{0, 0, 600, 800}, {0, 0, 600, 800}},
      {{612, 0, 600, 800}, {1224, 0, 600, 800}},
  };
  const wlr_box slot{612, 0, 600, 800};
  const std::optional<andromeda::SlideIn> slide = andromeda::slideInFrom(slot, members, kViewport);
  CHECK(slide.has_value());
  CHECK(sameBox(slide->from, {612, 0, 0, 800}));
  CHECK(slide->anchor.right);
  checkDisjointThroughout(std::vector<MotionBox>{members[0], members[1], {slide->from, slot}});
}

ANDROMEDA_TEST(openerBesideNoYielderHasNoSlide) {
  const MotionBox peer{{0, 0, 634, 800}, {0, 0, 634, 400}};
  CHECK(!andromeda::slideInFrom({646, 0, 634, 800}, std::span(&peer, 1), kViewport).has_value());
}

int main() { return RUN_TESTS(); }
