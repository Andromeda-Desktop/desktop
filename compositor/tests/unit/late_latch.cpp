#include "check.h"
#include "output/late_latch.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

using andromeda::LateLatch;

namespace {

  constexpr uint64_t kMs = 1'000'000;
  constexpr uint64_t kSecond = 1'000 * kMs;

  // One display and one game that starts a frame every `frameNs` and commits it once drawn. The compositor gets a frame
  // event at each vblank. A commit at time t shows at the first vblank at least `kKernelNs` later.
  struct Run {
    double meanAgeMs = 0.0; // from the instant the game sampled its input to the vblank that shows the frame
    uint64_t shown = 0;
    uint64_t missed = 0;
    bool engaged = false;
  };

  Run simulate(uint64_t refreshNs, uint64_t frameNs, bool latch, uint64_t kernelNs = kMs) {
    LateLatch late;
    const int source = 0;
    Run run;
    double ageNs = 0.0;
    uint64_t vblank = kSecond;
    const uint64_t end = vblank + 10 * kSecond;
    const auto newest = [&](uint64_t now) { return now / frameNs; }; // frames committed by `now`
    uint64_t lastShown = 0;
    while (vblank < end) {
      const uint64_t now = vblank + 100'000; // the event reaches the compositor a little after the vblank
      late.observe(&source, newest(now), now, refreshNs);
      const uint64_t until = latch ? late.holdUntil(now, vblank) : 0;
      const uint64_t commit = until != 0 ? until : now;
      const uint64_t frame = newest(commit);
      if (until != 0) {
        late.committed();
      }
      uint64_t show = vblank + refreshNs;
      while (show < commit + kernelNs) {
        show += refreshNs;
      }
      if (frame != lastShown) {
        lastShown = frame;
        // Frame n is committed at n * frameNs; its input was read one frame earlier.
        ageNs += static_cast<double>(show - (frame - 1) * frameNs);
        ++run.shown;
      }
      late.presented(show);
      vblank = show;
    }
    run.meanAgeMs = ageNs / static_cast<double>(run.shown) / 1e6;
    run.missed = late.missed();
    run.engaged = late.engaged();
    return run;
  }

} // namespace

ANDROMEDA_TEST(anUncappedGameIsShownFresher) {
  struct Case {
    uint64_t hz;
    uint64_t fps;
  };
  for (const Case c : {Case{60, 144}, Case{60, 300}, Case{144, 300}, Case{144, 500}}) {
    const uint64_t refresh = kSecond / c.hz;
    const Run off = simulate(refresh, kSecond / c.fps, false);
    const Run on = simulate(refresh, kSecond / c.fps, true);
    std::printf("%3d Hz, %3d fps: input to screen %.1f ms, latched %.1f ms\n", static_cast<int>(c.hz),
                static_cast<int>(c.fps), off.meanAgeMs, on.meanAgeMs);
    CHECK(on.engaged);
    CHECK_EQ(on.missed, uint64_t{0});
    // No frame is lost, and each is fresher by a refresh less the margin, give or take one of the game's frames.
    CHECK(on.shown + 2 >= off.shown);
    const double refreshMs = static_cast<double>(refresh) / 1e6;
    CHECK(off.meanAgeMs - on.meanAgeMs > refreshMs - 1.5 - 1000.0 / static_cast<double>(c.fps));
  }
}

ANDROMEDA_TEST(aGameAtTheRefreshRateIsNeverHeld) {
  const uint64_t refresh = kSecond / 60;
  for (const uint64_t frame : {refresh, refresh * 2, refresh - refresh / 20}) {
    CHECK(!simulate(refresh, frame, true).engaged);
  }
}

ANDROMEDA_TEST(aLateDisplayWidensTheMarginThenStops) {
  const uint64_t refresh = kSecond / 60;
  // The hardware needs 2.7 ms: three misses, then every frame makes it.
  const Run slow = simulate(refresh, kSecond / 300, true, 2'700'000);
  CHECK_EQ(slow.missed, uint64_t{3});
  // It never makes it: the margin runs out and the display draws as before for the rest of the run.
  const Run never = simulate(refresh, kSecond / 300, true, 6 * kMs);
  CHECK_EQ(never.missed, uint64_t{6});
}

ANDROMEDA_TEST(noHoldWithoutAKnownVblank) {
  const uint64_t refresh = kSecond / 60;
  LateLatch late;
  const int source = 0;
  late.observe(&source, 0, kSecond, refresh);
  late.observe(&source, 200, 2 * kSecond, refresh);
  CHECK(late.engaged());
  CHECK(late.holdUntil(2 * kSecond, 2 * kSecond) != 0);
  CHECK_EQ(late.holdUntil(2 * kSecond, 0), uint64_t{0});
  // The last vblank is too old to predict the next one from.
  CHECK_EQ(late.holdUntil(2 * kSecond, kSecond), uint64_t{0});
  // Already inside the margin.
  CHECK_EQ(late.holdUntil(2 * kSecond + refresh - kMs, 2 * kSecond), uint64_t{0});
  // Another game, a mode change or variable refresh starts over.
  const int other = 0;
  late.observe(&other, 500, 2 * kSecond, refresh);
  CHECK(!late.engaged());
}

int main() { return RUN_TESTS(); }
