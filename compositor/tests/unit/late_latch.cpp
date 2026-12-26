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

  // One display and one client that starts a frame at each frame callback and commits it `drawNs` later. The compositor
  // sends the callback when it commits.
  Run simulatePaced(uint64_t refreshNs, uint64_t drawNs, bool latch, uint64_t kernelNs = kMs) {
    LateLatch late;
    const int source = 0;
    Run run;
    double ageNs = 0.0;
    uint64_t vblank = kSecond;
    const uint64_t end = vblank + 10 * kSecond;
    uint64_t frames = 0;
    uint64_t drawStart = vblank;
    uint64_t drawEnd = vblank + drawNs; // 0: the client waits for a callback
    uint64_t newestStart = 0;           // when the newest committed, unshown frame sampled its input
    const auto arrive = [&](uint64_t now) {
      if (drawEnd != 0 && drawEnd <= now) {
        ++frames;
        newestStart = drawStart;
        drawEnd = 0;
      }
    };
    while (vblank < end) {
      const uint64_t now = vblank + 100'000;
      arrive(now);
      late.observe(&source, frames, now, refreshNs);
      const uint64_t until = latch ? late.holdUntil(now, vblank) : 0;
      const uint64_t commit = until != 0 ? until : now;
      arrive(commit);
      if (until != 0) {
        late.committed();
      }
      uint64_t show = vblank + refreshNs;
      while (show < commit + kernelNs) {
        show += refreshNs;
      }
      if (newestStart != 0) {
        ageNs += static_cast<double>(show - newestStart);
        ++run.shown;
        newestStart = 0;
      }
      if (drawEnd == 0) {
        drawStart = commit;
        drawEnd = commit + drawNs;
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
    const double heldMs = static_cast<double>(refresh - LateLatch::startMargin(refresh)) / 1e6;
    CHECK(off.meanAgeMs - on.meanAgeMs > heldMs - 1000.0 / static_cast<double>(c.fps));
  }
}

ANDROMEDA_TEST(aClientThatFollowsTheDisplayIsShownSooner) {
  for (const uint64_t hz : {uint64_t{60}, uint64_t{144}}) {
    const uint64_t refresh = kSecond / hz;
    for (const uint64_t draw : {refresh / 8, refresh / 2}) {
      const Run off = simulatePaced(refresh, draw, false);
      const Run on = simulatePaced(refresh, draw, true);
      std::printf("%3d Hz, drawn in %.1f ms: input to screen %.1f ms, latched %.1f ms\n", static_cast<int>(hz),
                  static_cast<double>(draw) / 1e6, off.meanAgeMs, on.meanAgeMs);
      CHECK(on.engaged);
      CHECK_EQ(on.missed, uint64_t{0});
      CHECK(on.shown + 2 >= off.shown);
      // The callback comes a refresh less the margin later, and the frame still shows at the same vblank. The mean
      // includes the first window, which runs unheld.
      CHECK(off.meanAgeMs - on.meanAgeMs > 0.8 * static_cast<double>(refresh - LateLatch::startMargin(refresh)) / 1e6);
    }
  }
}

ANDROMEDA_TEST(aSourceSlowerThanTheDisplayIsNeverHeld) {
  const uint64_t refresh = kSecond / 60;
  // 30 and 45 frames per second, and a client that needs more than a refresh per frame.
  for (const uint64_t frame : {refresh * 2, refresh * 4 / 3}) {
    CHECK(!simulate(refresh, frame, true).engaged);
  }
  CHECK(!simulatePaced(refresh, refresh + refresh / 4, true).engaged);
}

ANDROMEDA_TEST(aLateDisplayWidensTheMarginThenStops) {
  const uint64_t refresh = kSecond / 60;
  // Hardware that needs 3.5 ms never misses.
  CHECK_EQ(simulate(refresh, kSecond / 300, true, 3'500'000).missed, uint64_t{0});
  // The hardware needs 4.7 ms: two steps of two misses each, then every frame makes it.
  const Run slow = simulate(refresh, kSecond / 300, true, 4'700'000);
  CHECK_EQ(slow.missed, uint64_t{4});
  // It never makes it: the margin runs out and the display draws as before for the rest of the run.
  const Run never = simulate(refresh, kSecond / 300, true, 8 * kMs);
  CHECK_EQ(never.missed, uint64_t{10});
}

ANDROMEDA_TEST(aNewClientKeepsTheMarginTheDisplayNeeded) {
  const uint64_t refresh = kSecond / 60;
  LateLatch late;
  uint64_t vblank = kSecond;
  // An uncapped client on hardware that needs 4.7 ms.
  const auto play = [&](const void* source) {
    uint64_t frames = 0;
    for (int i = 0; i < 300; ++i) {
      const uint64_t now = vblank + 100'000;
      frames += 5;
      late.observe(source, frames, now, refresh);
      const uint64_t until = late.holdUntil(now, vblank);
      if (until != 0) {
        late.committed();
      }
      uint64_t show = vblank + refresh;
      while (show < (until != 0 ? until : now) + 4'700'000) {
        show += refresh;
      }
      late.presented(show);
      vblank = show;
    }
  };
  const int first = 0;
  const int second = 0;
  play(&first);
  CHECK_EQ(late.missed(), uint64_t{4});
  // The first client leaves the screen and another takes it: the display has not changed.
  late.reset();
  play(&second);
  CHECK_EQ(late.missed(), uint64_t{4});
  // Another refresh rate starts from its own default again.
  late.observe(&second, 0, vblank, refresh / 2);
  CHECK_EQ(late.margin(), LateLatch::startMargin(refresh / 2));
}

ANDROMEDA_TEST(oneLateFrameLeavesTheMargin) {
  const uint64_t refresh = kSecond / 60;
  LateLatch late;
  const int source = 0;
  late.observe(&source, 0, kSecond, refresh);
  late.observe(&source, 200, 2 * kSecond, refresh);
  uint64_t vblank = 2 * kSecond;
  // A held frame that shows `refreshes` after the vblank it was held from.
  const auto frame = [&](uint64_t refreshes) {
    CHECK(late.holdUntil(vblank + 100'000, vblank) != 0);
    late.committed();
    vblank += refreshes * refresh;
    late.presented(vblank);
  };
  // A buffer the client was still drawing misses once; the display is not slower for it.
  frame(2);
  frame(1);
  frame(2);
  frame(1);
  CHECK_EQ(late.missed(), uint64_t{2});
  CHECK_EQ(late.margin(), LateLatch::startMargin(refresh));
  // Two in a row are the display's.
  frame(2);
  frame(2);
  CHECK_EQ(late.margin(), LateLatch::startMargin(refresh) + LateLatch::kMarginStep);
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
