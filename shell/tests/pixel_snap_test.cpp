// Where a picture is put on the pixel grid: at rest on whole pixels, so it stays sharp; growing, shrinking or turned
// just where it is, so that both its edges move evenly and it does not tremble.
#include "render/core/mat3.h"
#include "render/core/pixel_snap.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cmath>

namespace {

  constexpr float kIcon = 24.0F;

  // The left edge of an icon that is drawn `scale` large around `centre`.
  float leftEdge(float centre, float scale, float renderScale) {
    Mat3 at = Mat3::translation(centre - kIcon * scale * 0.5F, 0.0F) * Mat3::scale(scale, scale);
    snapOriginToPixels(at, renderScale, scale != 1.0F);
    return at.m[6];
  }

  void checkRest() {
    for (const float renderScale : {1.0F, 1.25F, 1.5F, 2.0F}) {
      const float pixels = leftEdge(100.3F, 1.0F, renderScale) * renderScale;
      TEST_CHECK(std::abs(pixels - std::round(pixels)) < 0.001F);
    }
  }

  void checkGrowth() {
    for (const float renderScale : {1.0F, 1.25F, 1.5F, 2.0F}) {
      for (float scale = 1.001F; scale < 1.45F; scale += 0.001F) {
        TEST_CHECK(std::abs(leftEdge(100.3F, scale, renderScale) - (100.3F - kIcon * scale * 0.5F)) < 0.001F);
      }
      // From rest it leaves by no more than the half pixel it was held by.
      const float leaves = leftEdge(100.3F, 1.001F, renderScale) - leftEdge(100.3F, 1.0F, renderScale);
      TEST_CHECK(std::abs(leaves) <= 0.5F / renderScale + 0.02F);
    }
  }

  // A surface that is drawn larger as a whole, as the island with a larger bar.
  void checkScaledSurface() {
    Mat3 at = Mat3::scale(1.25F, 1.25F) * Mat3::translation(10.3F, 7.1F);
    snapOriginToPixels(at, 1.0F, false);
    TEST_CHECK(at.m[6] == std::round(at.m[6]) && at.m[7] == std::round(at.m[7]));
  }

  void checkTurned() {
    Mat3 turned = Mat3::translation(10.4F, 20.4F) * Mat3::rotation(0.3F);
    snapOriginToPixels(turned, 1.0F, false);
    TEST_CHECK(turned.m[6] == 10.4F && turned.m[7] == 20.4F);
  }

} // namespace

TEST_MAIN(pixel_snap) {
  checkRest();
  checkGrowth();
  checkScaledSurface();
  checkTurned();
  return 0;
}
