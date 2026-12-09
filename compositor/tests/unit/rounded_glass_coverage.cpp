#include "scene/rounded_glass_coverage.h"

#include "check.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace {

  struct Rect {
    double x, y, width, height;
  };

  struct Box {
    int x, y, width, height;
  };

  constexpr Box kOutput{0, 0, 200, 150};
  constexpr double kSmoothing = 0.6;

  auto clippedInterior(const Rect& shape, double radius, float opacity = 1.0F, Box clip = kOutput) {
    std::vector<Box> bands;
    andromeda::roundedGlassInterior(shape, radius, kSmoothing, opacity, clip, [&](int x, int y, int w, int h) {
      bands.push_back({x, y, w, h});
    });
    return bands;
  }

  bool covers(const std::vector<Box>& bands, int x, int y) {
    return std::ranges::any_of(bands, [=](const Box& box) {
      return x >= box.x && x < box.x + box.width && y >= box.y && y < box.y + box.height;
    });
  }

  // Same round-rect formula as the renderer, sampled with fractional logical bounds.
  double roundRectDistance(const Rect& rect, double radius, double x, double y) {
    const double half = std::min(rect.width, rect.height) * 0.5;
    const double s = radius > 0.0 ? std::clamp((half / radius - 1.0) / 0.88, 0.0, kSmoothing) : 0.0;
    const double e = std::min(radius * (1.0 + 0.88 * s), half);
    const double qx = std::abs(x - rect.x - rect.width * 0.5) - rect.width * 0.5 + e;
    const double qy = std::abs(y - rect.y - rect.height * 0.5) - rect.height * 0.5 + e;
    if (s > 0.001 && qx > 0.0 && qy > 0.0) {
      const double n = 2.0 + 5.0 * s;
      return (std::pow(std::pow(qx / e, n) + std::pow(qy / e, n), 1.0 / n) - 1.0) * e;
    }
    return std::min(std::max(qx, qy), 0.0) + std::hypot(std::max(qx, 0.0), std::max(qy, 0.0)) - e;
  }

} // namespace

ANDROMEDA_TEST(touchingOrBarelyCrossingDoesNotCullARearCard) {
  const Box rear{0, 20, 100, 80};
  for (double x : {100.0, 99.75, 99.0}) {
    CHECK(clippedInterior({x, 20, 80, 80}, 16, 1.0F, rear).empty());
  }
  const auto deeplyOverlapping = clippedInterior({86, 20, 80, 80}, 16, 1.0F, rear);
  CHECK(covers(deeplyOverlapping, 93, 60));
  CHECK(!covers(deeplyOverlapping, 80, 60));
  CHECK(!covers(deeplyOverlapping, 88, 21));
}

ANDROMEDA_TEST(frontOpacityAndTinyGeometryCannotOcclude) {
  CHECK(clippedInterior({30, 20, 100, 70}, 12, 0.0F).empty());
  CHECK(clippedInterior({30, 20, 100, 70}, 12, 0.95F).empty());
  CHECK(clippedInterior({30, 20, 100, 70}, 12, 0.999F).empty());
  CHECK(clippedInterior({30, 20, 1.5, 1.5}, 1.5).empty());
  CHECK(covers(clippedInterior({30, 20, 100, 70}, 12), 70, 70));
}

ANDROMEDA_TEST(cutIsOutputBoundedAndStaysInsideRoundedContours) {
  for (double offset : {0.0, 0.25, 0.6, 0.95}) {
    for (double radius : {0.0, 9.0, 18.0, 32.0}) {
      const Rect card{-10.0 + offset, 13.0 + offset, 72.0, 70.0};
      const Box bounds{1, 17, 50, 65};
      const auto bands = clippedInterior(card, radius, 1.0F, bounds);
      CHECK(covers(bands, 25, 45));
      for (const Box& band : bands) {
        CHECK(band.x >= bounds.x && band.y >= bounds.y &&
              band.x + band.width <= bounds.x + bounds.width && band.y + band.height <= bounds.y + bounds.height);
        for (double x : {static_cast<double>(band.x), static_cast<double>(band.x + band.width)}) {
          for (double y : {static_cast<double>(band.y), static_cast<double>(band.y + band.height)}) {
            // Even the edges of each emitted logical pixel lie behind the renderer's AA band.
            CHECK(roundRectDistance(card, radius, x, y) <= -0.99);
          }
        }
      }
    }
  }
}

int main() { return andromeda::test::runAll(); }
