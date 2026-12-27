#include "input/pointer_shake.h"

#include "check.h"

#include <cmath>
#include <numbers>

using andromeda::PointerShake;

namespace {

  struct Track {
    PointerShake shake;
    uint32_t now = 1000;
    bool started = false;
    uint32_t startedAt = 0;

    void to(uint32_t timeMsec, double x, double y) {
      now = timeMsec;
      if (shake.move(timeMsec, x, y) && !started) {
        started = true;
        startedAt = timeMsec;
      }
    }

    // `legs` runs of `reach` pixels there and back along x, each `legMsec` long, one event every `stepMsec`.
    void sweep(int legs, double reach, uint32_t legMsec, uint32_t stepMsec = 8, double slope = 0.0) {
      for (int leg = 0; leg < legs; ++leg) {
        for (uint32_t at = stepMsec; at <= legMsec; at += stepMsec) {
          const double along = reach * at / legMsec;
          const double x = leg % 2 == 0 ? along : reach - along;
          to(now + stepMsec, 500.0 + x, 400.0 + (x * slope));
        }
      }
    }
  };

} // namespace

ANDROMEDA_TEST(aShakeIsSeenAlongAnyAxis) {
  for (const double slope : {0.0, 1.0, -3.0}) {
    Track track;
    track.sweep(8, 300.0, 100, 8, slope);
    CHECK(track.started);
    CHECK(track.shake.shaking());
    // Four crossings, and at most one more.
    CHECK(track.startedAt - 1000 >= 390);
    CHECK(track.startedAt - 1000 <= 520);
  }
}

ANDROMEDA_TEST(aFastMouseIsJudgedAsASlowOne) {
  Track slow;
  slow.sweep(8, 300.0, 100, 10);
  Track fast;
  fast.sweep(8, 300.0, 100, 1);
  CHECK(slow.started);
  CHECK(fast.started);
  CHECK(std::abs(static_cast<int>(slow.startedAt) - static_cast<int>(fast.startedAt)) <= 30);
}

ANDROMEDA_TEST(ordinaryMotionIsNoShake) {
  Track across;
  across.sweep(1, 2500.0, 400);
  CHECK(!across.started);

  // There and back, as from a text to a menu.
  Track back;
  back.sweep(2, 900.0, 250);
  CHECK(!back.started);

  // Along the lines of a text.
  Track lines;
  lines.sweep(10, 600.0, 300);
  CHECK(!lines.started);

  // A small hand motion over a button.
  Track small;
  small.sweep(20, 60.0, 40);
  CHECK(!small.started);

  // Circles, two a second.
  Track circles;
  for (uint32_t at = 0; at <= 2000; at += 8) {
    const double angle = 2.0 * std::numbers::pi * at / 500.0;
    circles.to(1000 + at, 500.0 + (150.0 * std::cos(angle)), 500.0 + (150.0 * std::sin(angle)));
  }
  CHECK(!circles.started);
}

ANDROMEDA_TEST(aShakeEndsWithTheMotion) {
  Track track;
  track.sweep(8, 300.0, 100);
  CHECK(track.shake.shaking());
  // It slows down without ending.
  track.sweep(4, 300.0, 180);
  CHECK(track.shake.shaking());
  // The way to the thing that was looked for.
  for (int step = 1; step <= 70; ++step) {
    track.to(track.now + 8, 500.0 + (step * 14.0), 400.0);
  }
  CHECK(!track.shake.shaking());
}

ANDROMEDA_TEST(aRestStartsAnew) {
  Track track;
  track.sweep(3, 300.0, 100);
  track.now += 700;
  track.sweep(3, 300.0, 100);
  CHECK(!track.started);
}

ANDROMEDA_TEST(resetForgetsTheMotion) {
  Track track;
  track.sweep(3, 300.0, 100);
  CHECK(track.shake.restless());
  track.shake.reset();
  CHECK(!track.shake.restless());
  track.sweep(3, 300.0, 100);
  CHECK(!track.started);
}

ANDROMEDA_TEST(theEventClockMayWrap) {
  Track track;
  track.now = 0xFFFFFFFFU - 200;
  track.sweep(8, 300.0, 100);
  CHECK(track.shake.shaking());
}

int main() { return RUN_TESTS(); }
