#include "scene/border_ring.h"
#include "settings/appearance_settings.h"

#include "check.h"

#include <cmath>

using andromeda::makeBorderRing;
using andromeda::nestedRadius;

ANDROMEDA_TEST(insetWindowKeepsItsCardConcentric) {
  andromeda::AppearanceSettings appearance;
  for (double scale : {1.0, 1.25, 1.5}) {
    appearance.uiScale = scale;
    CHECK_EQ(andromeda::windowCornerRadius(appearance, false), static_cast<int>(std::lround(12 * scale)));
    const int radius = andromeda::windowCornerRadius(appearance, true);
    CHECK_EQ(radius, static_cast<int>(24 * scale));
    for (int border : {0, 1, 3}) {
      const auto ring = makeBorderRing(640, 480, radius, border, 0);
      CHECK_EQ(static_cast<int>(ring.inner.top_left), nestedRadius(radius, border));
    }
    CHECK_EQ(andromeda::windowCornerRadius(appearance, true, 0.5), static_cast<int>(12 * scale));
  }
  appearance.uiScale = 1.0;
  appearance.cornerScale = 0.5;
  CHECK_EQ(andromeda::windowCornerRadius(appearance, true), 16);
  appearance.cornerScale = 0.0;
  CHECK_EQ(andromeda::windowCornerRadius(appearance, true), 0);
  appearance.cornerScale = 2.0;
  appearance.cornerRadius = 9;
  CHECK_EQ(andromeda::windowCornerRadius(appearance, true), 18);
  appearance.cornerRadius = 0;
  CHECK_EQ(andromeda::windowCornerRadius(appearance, true), 0);
}

ANDROMEDA_TEST(nestedRadiusStaysRounded) {
  CHECK_EQ(nestedRadius(0, 4), 0);
  CHECK_EQ(nestedRadius(4, 4), 2);
  CHECK_EQ(nestedRadius(1, 9), 1);
  CHECK_EQ(nestedRadius(10, 4), 7);
}

ANDROMEDA_TEST(roundedRingIncludesRasterMargin) {
  constexpr int kWidth = 200;
  constexpr int kHeight = 120;
  constexpr int kThickness = 4;
  constexpr int kExtent = kThickness + 1;
  const auto ring = makeBorderRing(kWidth, kHeight, 10, kThickness, 0);

  CHECK_EQ(ring.box.x, -kExtent);
  CHECK_EQ(ring.box.y, -kExtent);
  CHECK_EQ(ring.box.width, kWidth + 2 * kExtent);
  CHECK_EQ(ring.box.height, kHeight + 2 * kExtent);
}

ANDROMEDA_TEST(ringHoleMatchesTheWindow) {
  constexpr int kWidth = 200;
  constexpr int kHeight = 120;
  constexpr int kThickness = 4;
  constexpr int kExtent = kThickness + 1;
  const auto ring = makeBorderRing(kWidth, kHeight, 10, kThickness, 0);

  CHECK_EQ(ring.hole.x, kExtent);
  CHECK_EQ(ring.hole.y, kExtent);
  CHECK_EQ(ring.hole.width, kWidth);
  CHECK_EQ(ring.hole.height, kHeight);
}

ANDROMEDA_TEST(ringUsesSmoothNestedRadii) {
  constexpr int kRadius = 8;
  const auto ring = makeBorderRing(200, 120, kRadius, 1, 8);

  CHECK_EQ(static_cast<int>(ring.outer.top_left), kRadius);
  CHECK_EQ(static_cast<int>(ring.seam.top_right), 4);
  CHECK_EQ(static_cast<int>(ring.inner.bottom_right), 4);
  CHECK_EQ(static_cast<int>(ring.outer.bottom_left), kRadius);
}

ANDROMEDA_TEST(squareRingKeepsSquareOuterEdge) {
  const auto ring = makeBorderRing(200, 120, 0, 4, 0);

  CHECK_EQ(static_cast<int>(ring.outer.top_left), 0);
  CHECK_EQ(static_cast<int>(ring.outer.bottom_right), 0);
  CHECK_EQ(ring.box.x, -5);
  CHECK_EQ(ring.hole.x, 5);
}

ANDROMEDA_TEST(paddingGrowsTheRingBoxAroundTheSameHole) {
  const auto plain = makeBorderRing(200, 120, 10, 4, 0);
  const auto padded = makeBorderRing(200, 120, 10, 4, 0, 16);
  CHECK_EQ(padded.box.x, plain.box.x - 16);
  CHECK_EQ(padded.box.y, plain.box.y - 16);
  CHECK_EQ(padded.box.width, plain.box.width + 32);
  CHECK_EQ(padded.box.height, plain.box.height + 32);
  CHECK_EQ(padded.hole.x, plain.hole.x + 16);
  CHECK_EQ(padded.hole.y, plain.hole.y + 16);
  CHECK_EQ(padded.hole.width, plain.hole.width);
  CHECK_EQ(padded.hole.height, plain.hole.height);
  CHECK_EQ(padded.inner.top_left, plain.inner.top_left);
  CHECK_EQ(padded.outer.top_left, plain.outer.top_left);
}

ANDROMEDA_TEST(paddingAloneSetsTheExtentOfARinglessBorder) {
  const auto ring = makeBorderRing(200, 120, 0, 0, 0, 12);
  CHECK_EQ(ring.box.x, -12);
  CHECK_EQ(ring.box.y, -12);
  CHECK_EQ(ring.box.width, 224);
  CHECK_EQ(ring.box.height, 144);
  CHECK_EQ(ring.hole.x, 12);
  CHECK_EQ(ring.hole.y, 12);
}

ANDROMEDA_TEST(negativePaddingIsClampedToZero) {
  const auto plain = makeBorderRing(200, 120, 10, 4, 0);
  const auto negative = makeBorderRing(200, 120, 10, 4, 0, -8);
  CHECK_EQ(negative.box.x, plain.box.x);
  CHECK_EQ(negative.box.width, plain.box.width);
  CHECK_EQ(negative.hole.x, plain.hole.x);
  CHECK_EQ(negative.hole.width, plain.hole.width);
}

int main() { return RUN_TESTS(); }
