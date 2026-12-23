#include "view/presented_crop.h"

#include "check.h"

#include <cmath>

ANDROMEDA_TEST(fullscreenCentersASmallerBuffer) {
  // A client that has not yet committed the fullscreen size sits centered in the
  // tile rather than pinned to a corner.
  CHECK_EQ(andromeda::fullscreenCenterOffset(1920, 1280), 320);
  CHECK_EQ(andromeda::fullscreenCenterOffset(1080, 800), 140);
}

ANDROMEDA_TEST(fullscreenCropsAnOversizedBufferEqually) {
  // Negative offset: the buffer is wider than the output, so it loses the same
  // amount from each side instead of being scaled.
  CHECK_EQ(andromeda::fullscreenCenterOffset(1920, 2560), -320);
}

ANDROMEDA_TEST(fullscreenOffsetIsZeroWithoutGeometry) {
  // A client with no committed geometry must not be shoved half an output over.
  CHECK_EQ(andromeda::fullscreenCenterOffset(1920, 0), 0);
  CHECK_EQ(andromeda::fullscreenCenterOffset(1920, -1), 0);
}

ANDROMEDA_TEST(cropSelectsTheWholeBufferWhenNothingIsHidden) {
  const wlr_fbox base{0, 0, 1200, 900};
  const wlr_box geometry{0, 0, 1200, 900};
  // Presented at the committed size, fully visible: the source is the whole buffer.
  const wlr_box content{0, 0, 1200, 900};
  const wlr_box clip{0, 0, 1200, 900};

  const wlr_fbox src = andromeda::presentedPiece(base, geometry, content, clip, 0, 0, 1200, 900).src;

  CHECK_EQ(static_cast<int>(src.x), 0);
  CHECK_EQ(static_cast<int>(src.y), 0);
  CHECK_EQ(static_cast<int>(src.width), 1200);
  CHECK_EQ(static_cast<int>(src.height), 900);
}

ANDROMEDA_TEST(aSmallerBufferExtendsToItsBoxUnscaled) {
  // A 620x420 surface with a 10 px shadow margin around a 600x400 geometry, in an 800x400 box.
  const wlr_fbox base{0, 0, 620, 420};
  const wlr_box geometry{10, 10, 600, 400};
  const wlr_box clip{10, 10, 800, 400};

  const auto left = andromeda::presentedPiece(base, geometry, geometry, clip, 0, 0, 620, 420, 0, 0, true);
  CHECK_EQ(left.dest.x, 10);
  CHECK_EQ(left.dest.width, 800);
  CHECK_EQ(left.fill.x, 0);
  CHECK_EQ(left.fill.width, 600);
  CHECK_EQ(static_cast<int>(left.src.x), 10);
  CHECK_EQ(static_cast<int>(left.src.width), 600);

  const auto right = andromeda::presentedPiece(base, geometry, geometry, clip, 0, 0, 620, 420, 200, 0, true);
  CHECK_EQ(right.dest.x, 10);
  CHECK_EQ(right.dest.width, 800);
  CHECK_EQ(right.fill.x, 200);
  CHECK_EQ(right.fill.width, 600);

  // A subsurface inside the window reaches no edge, so it keeps its own size.
  const auto inner = andromeda::presentedPiece({0, 0, 50, 50}, geometry, geometry, clip, 100, 100, 50, 50, 0, 0, true);
  CHECK_EQ(inner.dest.width, 50);
  CHECK_EQ(inner.fill.width, 0);
}

ANDROMEDA_TEST(cropScalesTheSourceByThePresentedShrink) {
  // Animating down to half size: each presented pixel covers two buffer pixels,
  // so a full-width visible box still selects the full-width source.
  const wlr_fbox base{0, 0, 1200, 900};
  const wlr_box geometry{0, 0, 1200, 900};
  const wlr_box content{0, 0, 600, 450};
  const wlr_box clip{0, 0, 600, 450};

  const wlr_fbox src = andromeda::presentedPiece(base, geometry, content, clip, 0, 0, 1200, 900).src;

  CHECK_EQ(static_cast<int>(src.width), 1200);
  CHECK_EQ(static_cast<int>(src.height), 900);
}

ANDROMEDA_TEST(cropSelectsOnlyTheVisibleHalf) {
  // Presented at half size with only the left half on this output.
  const wlr_fbox base{0, 0, 1200, 900};
  const wlr_box geometry{0, 0, 1200, 900};
  const wlr_box content{0, 0, 600, 450};
  const wlr_box clip{0, 0, 300, 450};

  const wlr_fbox src = andromeda::presentedPiece(base, geometry, content, clip, 0, 0, 1200, 900).src;

  CHECK_EQ(static_cast<int>(src.x), 0);
  CHECK_EQ(static_cast<int>(src.width), 600);
}

ANDROMEDA_TEST(cropHonoursTheSurfaceViewport) {
  // A client with a viewport: the buffer is twice the surface size, so every
  // surface coordinate maps to two buffer pixels on top of the presented scale.
  const wlr_fbox base{0, 0, 2400, 1800};
  const wlr_box geometry{0, 0, 1200, 900};
  const wlr_box content{0, 0, 1200, 900};
  const wlr_box clip{0, 0, 600, 900};

  const wlr_fbox src = andromeda::presentedPiece(base, geometry, content, clip, 0, 0, 1200, 900).src;

  CHECK_EQ(static_cast<int>(src.width), 1200);
  CHECK_EQ(static_cast<int>(src.height), 1800);
}

ANDROMEDA_TEST(cropNeverReachesOutsideTheBuffer) {
  // A clip extending past the surface must clamp, not sample garbage.
  const wlr_fbox base{0, 0, 1200, 900};
  const wlr_box geometry{0, 0, 1200, 900};
  const wlr_box content{0, 0, 1200, 900};
  const wlr_box clip{600, 0, 1200, 900};

  const wlr_fbox src = andromeda::presentedPiece(base, geometry, content, clip, 0, 0, 1200, 900).src;

  CHECK(src.x >= base.x);
  CHECK(src.x + src.width <= base.x + base.width);
  CHECK(src.y + src.height <= base.y + base.height);
}

ANDROMEDA_TEST(cropIsEmptyForDegenerateInput) {
  const wlr_fbox base{0, 0, 1200, 900};
  const wlr_box geometry{0, 0, 1200, 900};
  const wlr_box clip{0, 0, 100, 100};

  // A zero-width presented box would divide by zero.
  CHECK(andromeda::presentedPiece(base, geometry, {0, 0, 0, 900}, clip, 0, 0, 1200, 900).src.width <= 0);
  // A surface that has committed nothing yet.
  CHECK(andromeda::presentedPiece(base, geometry, {0, 0, 600, 450}, clip, 0, 0, 0, 0).src.width <= 0);
  // A client with no geometry.
  CHECK(andromeda::presentedPiece(base, {0, 0, 0, 0}, {0, 0, 600, 450}, clip, 0, 0, 1200, 900).src.width <= 0);
}

ANDROMEDA_TEST(aSubsurfaceScalesWithTheRoot) {
  // A window shrinking from 1200 to 600 wide is still presented at 900 while its new 600 px buffers arrive: the
  // root and its background subsurface (at 10,10, 580 wide) both stretch by 1.5, so the background still fills the
  // root and no backdrop shows beside it.
  const wlr_box geometry{0, 0, 600, 400};
  const wlr_box content{0, 0, 900, 400};
  const wlr_box clip{0, 0, 900, 400};

  const auto root = andromeda::presentedPiece({0, 0, 600, 400}, geometry, content, clip, 0, 0, 600, 400);
  const auto below = andromeda::presentedPiece({0, 0, 580, 380}, geometry, content, clip, 10, 10, 580, 380);

  CHECK_EQ(static_cast<int>(root.dest.width), 900);
  CHECK_EQ(static_cast<int>(below.dest.x), 15);
  CHECK_EQ(static_cast<int>(below.dest.width), 870);
  CHECK_EQ(static_cast<int>(below.src.width), 580);
}

ANDROMEDA_TEST(adjacentSubsurfacesStayJoinedAtAFractionalScale) {
  // A client that draws in tiles (Chrome's toolbar and page) is presented 1.3x while it redraws: the tile ending at
  // x 2 and the tile starting there must meet on the same output pixel, or the backdrop shows through the seam.
  const wlr_box geometry{0, 0, 10, 10};
  const wlr_box content{0, 0, 13, 13};
  const wlr_box clip{0, 0, 13, 13};

  const auto left = andromeda::presentedPiece({0, 0, 1, 10}, geometry, content, clip, 1, 0, 1, 10);
  const auto right = andromeda::presentedPiece({0, 0, 8, 10}, geometry, content, clip, 2, 0, 8, 10);

  CHECK_EQ(std::lround(left.dest.x) + std::lround(left.dest.width), std::lround(right.dest.x));
  CHECK_EQ(std::lround(right.dest.x) + std::lround(right.dest.width), 13);
}

ANDROMEDA_TEST(aSubsurfaceOutsideTheClipIsHidden) {
  const wlr_box geometry{0, 0, 600, 400};
  const wlr_box content{0, 0, 300, 400};
  const wlr_box clip{0, 0, 300, 400};
  // At x 700 it maps to 350, past the 300 wide presented box.
  CHECK(andromeda::presentedPiece({0, 0, 50, 50}, geometry, content, clip, 700, 0, 50, 50).dest.width <= 0);
}

int main() { return RUN_TESTS(); }
