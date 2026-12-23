#include "scene/grow_motion.h"

#include "check.h"

#include <cmath>

using andromeda::GrowMotion;

namespace {
  // Ticks 8 ms frames from `now` until the motion ends or `frames` have passed.
  void run(GrowMotion& motion, double& now, int frames) {
    for (int i = 0; i < frames && motion.animating(); ++i) {
      now += 8.0;
      motion.tick(now);
    }
  }
} // namespace

ANDROMEDA_TEST(aMenuGrowsInAndEndsHidden) {
  GrowMotion motion;
  double now = 1000.0;
  CHECK(!motion.shown());
  motion.tick(now);
  motion.open();
  CHECK(motion.shown());
  CHECK(motion.scale() < 1.0);
  CHECK_EQ(motion.opacity(), 0.0F);
  run(motion, now, 400);
  CHECK(!motion.animating());
  CHECK_EQ(motion.scale(), 1.0);
  CHECK_EQ(motion.opacity(), 1.0F);
  motion.close();
  CHECK(motion.shown());
  run(motion, now, 400);
  CHECK(!motion.shown());
}

ANDROMEDA_TEST(aMenuReopenedWhileItClosesGoesOnFromWhatShows) {
  GrowMotion motion;
  double now = 1000.0;
  motion.tick(now);
  motion.open();
  run(motion, now, 400);
  motion.close();
  run(motion, now, 6);
  const double scale = motion.scale();
  const float opacity = motion.opacity();
  CHECK(motion.shown());
  CHECK(scale < 1.0);
  CHECK(opacity > 0.0F && opacity < 1.0F);
  motion.open();
  CHECK_EQ(motion.scale(), scale);
  CHECK_EQ(motion.opacity(), opacity);
  // The speed carries over too: the next frame still moves the way the close did.
  now += 1.0;
  motion.tick(now);
  CHECK(motion.scale() <= scale);
  run(motion, now, 400);
  CHECK_EQ(motion.scale(), 1.0);
  CHECK_EQ(motion.opacity(), 1.0F);
}

ANDROMEDA_TEST(aSurfaceThatOnlyFadesNeverScales) {
  GrowMotion motion;
  motion.setFadeOnly(true);
  double now = 1000.0;
  motion.tick(now);
  motion.open();
  CHECK_EQ(motion.scale(), 1.0);
  run(motion, now, 5);
  CHECK_EQ(motion.scale(), 1.0);
  CHECK(motion.opacity() > 0.0F);
  motion.close();
  run(motion, now, 5);
  CHECK_EQ(motion.scale(), 1.0);
}

ANDROMEDA_TEST(theAnchorStaysInPlaceWhileAMenuGrows) {
  GrowMotion motion;
  motion.setAnchor(100.0, 50.0);
  double now = 1000.0;
  motion.tick(now);
  motion.open();
  const wlr_box rest{100, 50, 200, 300};
  const wlr_box grown = motion.apply(rest);
  CHECK_EQ(grown.x, 100);
  CHECK_EQ(grown.y, 50);
  CHECK(grown.width < 200);
  CHECK(grown.height < 300);
}

int main() { return RUN_TESTS(); }
