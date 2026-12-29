#include "check.h"
#include "output/frame_pace.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <vector>

using andromeda::FramePace;
using andromeda::FrameTimes;

namespace {

  constexpr uint64_t kMs = 1'000'000;
  constexpr uint64_t kSecond = 1'000 * kMs;
  constexpr uint64_t kRefresh60 = 16'666'667;

  struct Run {
    double rate = 0.0;     // frames a second, without the first second
    double longestMs = 0.0;
    double shortestMs = 1e9;
    std::vector<uint64_t> frames; // when each was committed
  };

  // A game that needs `drawNs(frame)` for a frame and has `images` buffers. It starts a frame as soon as one is free:
  // with one image that is a game that waits for its frame callback.
  template <typename Draw> Run simulate(double limit, std::size_t images, const FramePace::Display& display, Draw drawNs) {
    FramePace pace(limit);
    std::deque<uint64_t> free(images, kSecond);
    Run run;
    uint64_t now = kSecond;
    for (std::size_t frame = 0; now < 11 * kSecond; ++frame) {
      now = std::max(now, free.front()) + drawNs(frame);
      free.pop_front();
      free.push_back(pace.frame(now, display));
      run.frames.push_back(now);
    }
    std::size_t counted = 0;
    uint64_t first = 0;
    for (std::size_t i = 1; i < run.frames.size(); ++i) {
      if (run.frames[i - 1] < 2 * kSecond) {
        continue;
      }
      first = first == 0 ? run.frames[i - 1] : first;
      ++counted;
      const double lengthMs = static_cast<double>(run.frames[i] - run.frames[i - 1]) / 1e6;
      run.longestMs = std::max(run.longestMs, lengthMs);
      run.shortestMs = std::min(run.shortestMs, lengthMs);
    }
    run.rate = static_cast<double>(counted) * 1e9 / static_cast<double>(run.frames.back() - first);
    return run;
  }

  constexpr auto steady = [](uint64_t ns) { return [ns](std::size_t) { return ns; }; };
  // 3 to 7 ms, never twice the same in a row.
  constexpr auto uneven = [](std::size_t frame) { return (3 + frame * 7 % 5) * kMs; };

  bool near(double value, double wanted, double by) { return std::abs(value - wanted) <= by; }

} // namespace

// The limit holds with V-Sync and without it, whatever the number of buffers, on a variable refresh rate.
ANDROMEDA_TEST(limitHolds) {
  for (const std::size_t images : {1UZ, 2UZ, 3UZ, 4UZ}) {
    for (const double limit : {40.0, 60.0, 117.0}) {
      const Run run = simulate(limit, images, {}, uneven);
      std::printf("limit %.0f, %zu images: %.2f fps, %.2f to %.2f ms\n", limit, images, run.rate, run.shortestMs, run.longestMs);
      CHECK(near(run.rate, limit, 0.1));
      // A frame is off by what its drawing differs, never by a missed turn.
      CHECK(run.longestMs < 1000.0 / limit + 4.1);
      CHECK(run.shortestMs > 1000.0 / limit - 4.1);
    }
  }
}

// A game slower than the limit loses nothing.
ANDROMEDA_TEST(slowGameLosesNothing) {
  const Run run = simulate(60.0, 3, {}, steady(20 * kMs));
  CHECK(near(run.rate, 50.0, 0.1));
}

// One slow frame: the next ones keep the rhythm and never hurry past the limit.
ANDROMEDA_TEST(slowFrameKeepsRhythm) {
  const Run run = simulate(60.0, 2, {}, [](std::size_t frame) { return frame % 100 == 99 ? 60 * kMs : 4 * kMs; });
  std::vector<uint64_t> inWindow;
  for (std::size_t i = 0; i + 60 < run.frames.size(); ++i) {
    if (run.frames[i] > 2 * kSecond) {
      inWindow.push_back(run.frames[i + 60] - run.frames[i]);
    }
  }
  CHECK(std::ranges::min(inWindow) > kSecond - 34 * kMs); // never more than two frames early over a second
}

// Half of a 60 Hz display: every frame starts just after a vblank, two refreshes apart, though 30 a second is not
// exactly that and the clocks drift.
ANDROMEDA_TEST(halfRefreshLinesUp) {
  const FramePace::Display display{.refreshNs = kRefresh60, .vblankNs = kSecond - 3 * kMs};
  FramePace pace(30.0);
  uint64_t at = pace.frame(kSecond, display);
  for (int i = 0; i < 1000; ++i) {
    const uint64_t next = pace.frame(at + 5 * kMs, display);
    CHECK(next == at + 2 * kRefresh60);
    CHECK((next - display.vblankNs) % kRefresh60 == FramePace::kAfterVblank);
    at = next;
  }
}

// 45 on the same display fits no whole refresh: the limit stays 45.
ANDROMEDA_TEST(otherLimitsStay) {
  CHECK(near(simulate(45.0, 3, {.refreshNs = kRefresh60, .vblankNs = kSecond}, uneven).rate, 45.0, 0.1));
}

// The rates: 990 frames of 10 ms and ten of 50 ms are 96 a second with a 1% low of 20.
ANDROMEDA_TEST(rates) {
  FrameTimes times;
  uint64_t at = kSecond;
  for (int i = 0; i < 950; ++i) {
    at += i % 100 == 50 ? 50 * kMs : 10 * kMs;
    times.add(at);
  }
  const FrameTimes::Rates rates = times.rates(at);
  std::printf("now %.1f, 1%% low %.1f\n", rates.now, rates.onePercent.value_or(-1.0));
  CHECK(near(rates.now, 98.0, 3.0));
  CHECK(rates.onePercent.has_value() && near(*rates.onePercent, 20.0, 0.1));
  // A window that draws nothing has no rate, and a pause is no slow frame.
  CHECK(times.rates(at + 2 * kSecond).now == 0.0);
  at += 3 * kSecond;
  for (int i = 0; i < 200; ++i) {
    times.add(at += 10 * kMs);
  }
  CHECK(near(times.rates(at).now, 100.0, 1.0));
  CHECK(times.rates(at).onePercent.value_or(0.0) > 15.0);
}

// One slow frame stands out in its tenth of a second, and a pause does not.
ANDROMEDA_TEST(slowestFrames) {
  FrameTimes times;
  uint64_t at = 20 * kSecond;
  for (int i = 0; i < 300; ++i) {
    times.add(at += i == 200 ? 60 * kMs : 10 * kMs);
  }
  const auto slowest = times.slowest(at);
  CHECK(near(slowest.back(), 10.0, 0.01));
  CHECK(std::ranges::count_if(slowest, [](float time) { return time > 50.0F; }) == 1);
  CHECK(near(slowest[FrameTimes::kSlices - 1 - 9], 60.0, 0.01)); // 990 ms ago
  CHECK(slowest.front() == 0.0F);
  times.add(at += 2 * kSecond);
  CHECK(times.slowest(at).back() == 0.0F);
}

int main() { return RUN_TESTS(); }
