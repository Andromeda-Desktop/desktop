#include "check.h"
#include "output/late_latch.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <optional>
#include <random>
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
      late.observe(&source, newest(now), now, refreshNs, DRM_FORMAT_XRGB8888);
      const uint64_t until = latch ? late.plan(now, vblank, false).atNs : 0;
      const uint64_t commit = until != 0 ? until : now;
      const uint64_t frame = newest(commit);
      late.taking();
      late.committed();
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

  // One display and one client that starts a frame at each frame callback and commits it `drawNs` later, with a
  // compositor whose loop runs nothing during its busy stretches. `freeAt(t)` is the first instant from t on at which
  // the loop runs.
  struct Paced {
    uint64_t refreshNs = 0;
    std::function<uint64_t()> drawNs;
    std::function<uint64_t(uint64_t)> freeAt = [](uint64_t t) { return t; };
    bool latch = true;
    uint64_t kernelNs = kMs;
    // Whether something else asks for a frame at this instant.
    std::function<bool()> otherDamage = [] { return false; };
    // Paces itself: starts the next frame when it commits one, whatever the callbacks do.
    bool selfPaced = false;
  };

  struct PacedRun : Run {
    double lateAgeMs = 0.0;  // the mean age over the last five seconds
    uint64_t skipped = 0;    // refreshes without a new frame, after the first second
    uint64_t emptyEarly = 0; // commits ahead of the callbacks without a new frame
    uint64_t callbacks = 0;
    uint64_t refreshes = 0;
    uint64_t lateReady = 0; // frames that were there a refresh ahead, with the loop free in time, and did not show
  };

  PacedRun simulatePaced(const Paced& p) {
    using Take = LateLatch::Take;
    LateLatch late;
    const int source = 0;
    PacedRun run;
    double ageNs = 0.0;
    double lateAgeNs = 0.0;
    uint64_t lateShown = 0;
    const uint64_t start = kSecond;
    const uint64_t end = start + 10 * kSecond;
    uint64_t vblank = start; // the last one that passed
    uint64_t frames = 0;     // committed by the client
    uint64_t frameStart = 0; // of the newest
    uint64_t arrived = 0;    // when the newest came
    uint64_t taken = 0;      // newest frame given to the kernel
    uint64_t drawStart = start;
    uint64_t drawEnd = start + p.drawNs();
    struct Flip {
      uint64_t showAt = 0;
      uint64_t frame = 0;
      uint64_t frameStart = 0;
    };
    std::optional<Flip> flip;
    bool event = true; // the compositor wants a frame event
    uint64_t timer = 0;
    Take waits = Take::Now;
    bool unanswered = false; // the newest frame's callback, all that the compositor sees of a client that waits
    uint64_t callbackRefresh = 0;
    uint64_t heldRefresh = 0;
    const auto callback = [&](uint64_t now, uint64_t round) {
      ++run.callbacks;
      CHECK(callbackRefresh != round); // one round a refresh
      callbackRefresh = round;
      unanswered = false;
      if (drawEnd == 0) {
        drawStart = now;
        drawEnd = now + p.drawNs();
      }
    };
    const auto commit = [&](uint64_t now, bool early) {
      CHECK(!flip.has_value()); // the kernel takes one at a time
      if (early && frames == taken) {
        ++run.emptyEarly;
      }
      uint64_t show = vblank + p.refreshNs;
      while (show < now + p.kernelNs) {
        show += p.refreshNs;
      }
      flip = Flip{.showAt = show, .frame = frames, .frameStart = frameStart};
      taken = frames;
      late.taking();
      late.committed();
      event = false;
    };
    uint64_t now = start;
    while (vblank < end) {
      // The next thing that happens, then the instant the loop gets to it.
      uint64_t next = vblank + p.refreshNs;
      if (drawEnd != 0) {
        next = std::min(next, drawEnd);
      }
      if (timer != 0) {
        next = std::min(next, timer);
      }
      now = std::max(now, next);
      // Hardware and client run whatever the loop does.
      const uint64_t loop = p.freeAt(now);
      while (vblank + p.refreshNs <= loop) {
        vblank += p.refreshNs;
        ++run.refreshes;
        if (flip.has_value() && flip->showAt <= vblank) {
          if (flip->frame != 0 && flip->frameStart != 0) {
            ageNs += static_cast<double>(vblank - flip->frameStart);
            ++run.shown;
            if (vblank > end - 5 * kSecond) {
              lateAgeNs += static_cast<double>(vblank - flip->frameStart);
              ++lateShown;
            }
          }
          late.presented(vblank);
          flip.reset();
          event = true;
        } else if (vblank > start + 2 * kSecond) {
          ++run.skipped;
          if (frames != taken && arrived + p.refreshNs <= vblank && loop < vblank) {
            ++run.lateReady;
          }
        }
      }
      if (drawEnd != 0 && drawEnd <= loop) {
        ++frames;
        unanswered = true;
        frameStart = drawStart;
        arrived = drawEnd;
        drawEnd = 0;
        if (p.selfPaced) {
          drawStart = arrived;
          drawEnd = arrived + p.drawNs();
        }
        event = true;
      }
      now = loop;
      event = event || p.otherDamage();
      if (timer != 0 && timer <= now) {
        timer = 0;
        if (waits == Take::Early) {
          callback(now, heldRefresh);
        } else if (!flip.has_value()) {
          commit(now, false);
          if (callbackRefresh != vblank) {
            callback(now, vblank);
          }
        }
        waits = Take::Now;
        continue;
      }
      if (!event || flip.has_value()) {
        now += 1'000; // the loop moves on
        continue;
      }
      late.observe(&source, frames, now, p.refreshNs, DRM_FORMAT_XRGB8888);
      const LateLatch::Plan plan = p.latch ? late.plan(now, vblank, unanswered) : LateLatch::Plan{};
      event = false;
      switch (plan.take) {
      case Take::Hold:
        timer = plan.atNs;
        waits = Take::Hold;
        break;
      case Take::Early:
        timer = plan.atNs;
        waits = Take::Early;
        heldRefresh = vblank;
        commit(now, true);
        break;
      case Take::Now:
        timer = 0;
        waits = Take::Now;
        commit(now, false);
        if (callbackRefresh != vblank) {
          callback(now, vblank);
        }
        break;
      }
      CHECK(waits == Take::Now || (timer > now && timer < vblank + p.refreshNs)); // every wait ends in its refresh
    }
    run.meanAgeMs = ageNs / static_cast<double>(run.shown) / 1e6;
    run.lateAgeMs = lateAgeNs / static_cast<double>(lateShown) / 1e6;
    run.missed = late.missed();
    run.engaged = late.engaged();
    return run;
  }

  PacedRun simulatePaced(uint64_t refreshNs, uint64_t drawNs, bool latch) {
    return simulatePaced({.refreshNs = refreshNs, .drawNs = [drawNs] { return drawNs; }, .latch = latch});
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

ANDROMEDA_TEST(displayPacedYuyvDoesNotInheritAHoldFromAGame) {
  const uint64_t refresh = kSecond / 60;
  const int source = 0;
  LateLatch late;
  uint64_t vblank = kSecond;
  uint64_t frames = 0;
  auto observe = [&](uint32_t format, uint64_t framesPerRefresh, unsigned count) {
    for (unsigned i = 0; i < count; ++i) {
      vblank += refresh;
      frames += framesPerRefresh;
      late.observe(&source, frames, vblank, refresh, format);
    }
  };

  observe(DRM_FORMAT_XRGB8888, 1, 64);
  CHECK(late.engaged());
  CHECK(late.plan(vblank + kMs, vblank, true).take == LateLatch::Take::Early);
  // Same wl_surface, new buffer format: do not leak an old hold, even for the first window. Output's
  // Take::Now path ends the wait instead of arming a new timer, including a held callback round.
  observe(DRM_FORMAT_YUYV, 1, 1);
  CHECK(!late.engaged());
  CHECK(late.plan(vblank + kMs, vblank, true).take == LateLatch::Take::Now);
  observe(DRM_FORMAT_YUYV, 1, 64);
  CHECK(!late.engaged());
  for (const bool waits : {false, true}) {
    CHECK(late.plan(vblank + kMs, vblank, waits).take == LateLatch::Take::Now);
  }
  // Neither the source nor the format is blacklisted: a truly faster client may still overtake the output.
  observe(DRM_FORMAT_YUYV, 3, 64);
  CHECK(late.engaged());
  observe(DRM_FORMAT_YUYV, 1, 64);
  CHECK(!late.engaged());
  observe(DRM_FORMAT_XRGB8888, 1, 64);
  CHECK(late.engaged());
  // Losing the confirmed scanout format is conservative too, even if the old sample was from a game.
  CHECK(late.plan(vblank + kMs, vblank, true).take == LateLatch::Take::Early);
  observe(DRM_FORMAT_INVALID, 1, 1);
  CHECK(!late.engaged());
  CHECK(late.plan(vblank + kMs, vblank, true).take == LateLatch::Take::Now);
  observe(DRM_FORMAT_INVALID, 1, 64);
  CHECK(!late.engaged());
  CHECK(late.plan(vblank + kMs, vblank, false).take == LateLatch::Take::Now);
  observe(DRM_FORMAT_XRGB8888, 1, 64);
  CHECK(late.engaged());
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

ANDROMEDA_TEST(aBusyLoopCostsAFollowingClientNoFrame) {
  std::mt19937_64 random(7);
  for (const uint64_t hz : {uint64_t{60}, uint64_t{120}}) {
    const uint64_t refresh = kSecond / hz;
    // The loop is away for up to a refresh less 5 ms, once in every 200 to 500 ms.
    for (int round = 0; round < 40; ++round) {
      uint64_t from = 3 * kSecond;
      uint64_t length = 0;
      const auto freeAt = [&](uint64_t t) {
        while (t >= from + length) {
          from += 200 * kMs + random() % (300 * kMs);
          length = random() % (refresh - 5 * kMs);
        }
        return t >= from ? from + length : t;
      };
      const uint64_t draw = kMs / 2 + random() % (refresh / 8);
      const PacedRun run = simulatePaced(
          {.refreshNs = refresh, .drawNs = [draw] { return draw; }, .freeAt = freeAt,
           .otherDamage = [&] { return random() % 40 == 0; }}
      );
      CHECK(run.engaged);
      CHECK_EQ(run.emptyEarly, uint64_t{0});
      CHECK_EQ(run.lateReady, uint64_t{0});
      CHECK_EQ(run.skipped, uint64_t{0});
      CHECK(run.callbacks + 2 >= run.refreshes);
    }
  }
}

ANDROMEDA_TEST(aFollowingClientIsShownWithoutAddedDelay) {
  const uint64_t refresh = kSecond / 60;
  const PacedRun run = simulatePaced(refresh, 2 * kMs, true);
  // From the callback, one margin before a vblank, to the vblank after it.
  const double expected = static_cast<double>(refresh + LateLatch::startMargin(refresh)) / 1e6;
  // The first window runs without the latch and is in the mean.
  CHECK(run.meanAgeMs < expected + 1.0);
}

ANDROMEDA_TEST(aStallLeavesNoDelayBehind) {
  for (const uint64_t hz : {uint64_t{60}, uint64_t{120}}) {
    const uint64_t refresh = kSecond / hz;
    for (const bool selfPaced : {false, true}) {
      for (const uint64_t draw : {refresh / 2, refresh * 15 / 16, refresh}) {
        if (selfPaced != (draw != refresh / 2)) {
          continue;
        }
        for (uint64_t stall = refresh / 16; stall < 3 * refresh; stall += refresh / 16) {
          const auto freeAt = [&](uint64_t t) {
            return t >= 4 * kSecond && t < 4 * kSecond + stall ? 4 * kSecond + stall : t;
          };
          const PacedRun run = simulatePaced(
              {.refreshNs = refresh, .drawNs = [draw] { return draw; }, .freeAt = freeAt, .selfPaced = selfPaced}
          );
          // Drawn, then shown at the next vblank it can make; a refresh more is a queue that never empties.
          CHECK(run.lateAgeMs < static_cast<double>(draw + refresh + LateLatch::startMargin(refresh)) / 1e6 + 0.5);
          if (selfPaced) {
            CHECK_EQ(run.emptyEarly, uint64_t{0});
          }
        }
      }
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
      late.observe(source, frames, now, refresh, DRM_FORMAT_XRGB8888);
      const uint64_t until = late.plan(now, vblank, false).atNs;
      late.taking();
      late.committed();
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
  late.observe(&second, 0, vblank, refresh / 2, DRM_FORMAT_XRGB8888);
  CHECK_EQ(late.margin(), LateLatch::startMargin(refresh / 2));
}

ANDROMEDA_TEST(oneLateFrameLeavesTheMargin) {
  const uint64_t refresh = kSecond / 60;
  LateLatch late;
  const int source = 0;
  late.observe(&source, 0, kSecond, refresh, DRM_FORMAT_XRGB8888);
  late.observe(&source, 200, 2 * kSecond, refresh, DRM_FORMAT_XRGB8888);
  uint64_t vblank = 2 * kSecond;
  // A held frame that shows `refreshes` after the vblank it was held from.
  const auto frame = [&](uint64_t refreshes) {
    CHECK(late.plan(vblank + 100'000, vblank, false).take == LateLatch::Take::Hold);
    late.taking();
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

ANDROMEDA_TEST(lateFramesFarApartLeaveTheMargin) {
  const uint64_t refresh = kSecond / 60;
  LateLatch late;
  const int source = 0;
  uint64_t vblank = 2 * kSecond;
  uint64_t frames = 200;
  late.observe(&source, 0, kSecond, refresh, DRM_FORMAT_XRGB8888);
  late.observe(&source, frames, vblank, refresh, DRM_FORMAT_XRGB8888);
  const auto frame = [&](uint64_t refreshes, bool clientWaits) {
    late.observe(&source, ++frames, vblank + 100'000, refresh, DRM_FORMAT_XRGB8888);
    CHECK(late.plan(vblank + 100'000, vblank, clientWaits).take != LateLatch::Take::Now);
    late.taking();
    late.committed();
    vblank += refreshes * refresh;
    late.presented(vblank);
  };
  // The rate settles to one frame a refresh, so a client that waits is taken early.
  for (int i = 0; i < 100; ++i) {
    frame(1, true);
  }
  for (int i = 0; i < 6; ++i) {
    frame(2, false);
    for (int j = 0; j < 60; ++j) {
      frame(1, true);
    }
  }
  CHECK_EQ(late.missed(), uint64_t{6});
  CHECK_EQ(late.margin(), LateLatch::startMargin(refresh));
  // Early frames between two late ones close together say nothing about the display.
  frame(2, false);
  frame(1, true);
  frame(2, false);
  CHECK_EQ(late.margin(), LateLatch::startMargin(refresh) + LateLatch::kMarginStep);
}

ANDROMEDA_TEST(noHoldWithoutAKnownVblank) {
  const uint64_t refresh = kSecond / 60;
  LateLatch late;
  const int source = 0;
  late.observe(&source, 0, kSecond, refresh, DRM_FORMAT_XRGB8888);
  late.observe(&source, 200, 2 * kSecond, refresh, DRM_FORMAT_XRGB8888);
  CHECK(late.engaged());
  CHECK(late.plan(2 * kSecond, 2 * kSecond, false).atNs != 0);
  CHECK_EQ(late.plan(2 * kSecond, 0, false).atNs, uint64_t{0});
  // The last vblank is too old to predict the next one from.
  CHECK_EQ(late.plan(2 * kSecond, kSecond, false).atNs, uint64_t{0});
  // Already inside the margin.
  CHECK_EQ(late.plan(2 * kSecond + refresh - kMs, 2 * kSecond, false).atNs, uint64_t{0});
  // Another game, a mode change or variable refresh starts over.
  const int other = 0;
  late.observe(&other, 500, 2 * kSecond, refresh, DRM_FORMAT_XRGB8888);
  CHECK(!late.engaged());
}

int main() { return RUN_TESTS(); }
