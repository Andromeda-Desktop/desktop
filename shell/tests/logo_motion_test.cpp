#include "shell/auth/logo_motion.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <cmath>

namespace {

  bool near(float a, float b, float slack) { return std::abs(a - b) <= slack; }

  // The eye's underside.
  float foot(const LogoFrame& f) { return f.eyeY + f.eyeH * 0.5F + 7.0F; }

} // namespace

TEST_MAIN(logo_motion) {
  TEST_CHECK(near(logoDurationMs(false), 4728, 2));
  TEST_CHECK(near(logoDurationMs(true), 9438, 2));

  for (const bool peeks : {false, true}) {
    const float total = logoDurationMs(peeks);
    // It starts empty and ends as the finished logo.
    const LogoFrame first = logoFrameAt(peeks, 0);
    TEST_CHECK(first.base == 0.0F && first.eyeAlpha == 0.0F && first.final == 0.0F);
    TEST_CHECK(logoFrameAt(peeks, total).final == 1.0F);
    TEST_CHECK(logoGreetingMs(peeks) < total);
    // The A is drawing when the greeting starts.
    const float draw = logoFrameAt(peeks, logoGreetingMs(peeks)).draw;
    TEST_CHECK(draw > 0.0F && draw < 1.0F);

    // No jumps: at 1 ms steps the eye never moves faster than its falls, and never sinks into the ground.
    LogoFrame before = first;
    for (float t = 1.0F; t < total; t += 1.0F) {
      const LogoFrame f = logoFrameAt(peeks, t);
      TEST_CHECK(near(f.eyeX, before.eyeX, 1.0F) && near(foot(f), foot(before), 4.0F));
      TEST_CHECK(near(f.eyeH, before.eyeH, 9.0F) && near(f.eyeTurn, before.eyeTurn, 0.6F));
      TEST_CHECK(near(f.dip, before.dip, 0.5F) && near(f.tilt, before.tilt, 0.5F) && near(f.spin, before.spin, 0.1F));
      TEST_CHECK(near(f.lookX, before.lookX, 0.5F) && near(f.open, before.open, 0.05F));
      TEST_CHECK(foot(f) <= 468.5F);
      TEST_CHECK(f.speckCount >= 0 && f.speckCount <= LogoFrame::kMaxSpecks);
      before = f;
    }
    // Just before the end every part is where the finished picture has it.
    const LogoFrame last = logoFrameAt(peeks, total - 1.0F);
    const LogoFrame rest;
    TEST_CHECK(
        near(last.eyeX, rest.eyeX, 0.5F) && near(last.eyeY, rest.eyeY, 0.5F) && near(last.eyeH, rest.eyeH, 0.5F)
    );
    TEST_CHECK(near(last.tilt, rest.tilt, 0.5F) && near(last.spin, rest.spin, 0.02F) && last.open == 0.0F);
  }

  // Peeks: only where asked for, first over the bottom, then over the top, level with the edge outside their time.
  TEST_CHECK(!logoPeekAt(false, 1500.0F));
  TEST_CHECK(!logoPeekAt(true, 100.0F) && !logoPeekAt(true, 5400.0F));
  TEST_CHECK(logoPeekAt(true, 1500.0F) && !logoPeekAt(true, 1500.0F)->top && logoPeekAt(true, 1500.0F)->inset > 30.0F);
  TEST_CHECK(logoPeekAt(true, 4000.0F) && logoPeekAt(true, 4000.0F)->top);
  TEST_CHECK(logoPeekAt(true, 251.0F)->inset < -70.0F && logoPeekAt(true, 2889.0F)->inset < -70.0F);

  // A key at any moment: from the frame on screen to the finished logo, without a jump at either end.
  for (const float at : {200.0F, 900.0F, 1400.0F, 2780.0F, 3300.0F}) {
    const LogoFrame from = logoFrameAt(false, at);
    const LogoFrame start = logoHurried(from, 0.0F);
    TEST_CHECK(near(start.eyeX, from.eyeX, 0.01F) && near(start.eyeY, from.eyeY, 0.01F) && start.final == from.final);
    const LogoFrame end = logoHurried(from, kLogoHurryMs - 1.0F);
    TEST_CHECK(near(end.eyeX, 256.0F, 0.5F) && near(end.eyeY, 328.0F, 0.5F) && end.final > 0.99F);
    TEST_CHECK(logoHurried(from, kLogoHurryMs).final == 1.0F);
  }
  TEST_CHECK(logoPeekHurried({.inset = 32.0F}, kLogoHurryMs).inset < -78.0F);
  return 0;
}
