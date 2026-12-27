// The minute without input that makes the user idle is counted on a clock that setting the time does not move.
#include "core/screen_activity_recorder.h"

#include "check.h"

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
#include <vector>
#include <wayland-server-core.h>

using andromeda::ScreenActivityRecorder;
using andromeda::SessionEvent;

namespace {

  constexpr std::int64_t kHour = 3600;

  std::int64_t wall = 0;    // seconds since 1970
  std::int64_t running = 0; // seconds since boot
  // The recorder's countdown, known by its full length, and what was asked of it since; here it fires at once.
  constexpr int kFullMs = 60'000;
  wl_event_source* countdown = nullptr;
  std::vector<int> delays;

} // namespace

extern "C" int __wrap_clock_gettime(clockid_t clock, timespec* out) {
  *out = {.tv_sec = clock == CLOCK_REALTIME || clock == CLOCK_REALTIME_COARSE ? wall : running, .tv_nsec = 0};
  return 0;
}

extern "C" int __real_wl_event_source_timer_update(wl_event_source*, int);
extern "C" int __wrap_wl_event_source_timer_update(wl_event_source* source, int delay) {
  if (delay == kFullMs) {
    countdown = source;
  }
  if (source != countdown) {
    return __real_wl_event_source_timer_update(source, delay);
  }
  delays.push_back(delay);
  return __real_wl_event_source_timer_update(source, 1);
}

namespace {

  struct Fixture {
    Fixture() {
      wall = 1'766'700'000;
      running = 5000;
      delays.clear();
      loop = wl_event_loop_create();
      recorder = std::make_unique<ScreenActivityRecorder>(loop, false);
      recorder->setEventListener([this](SessionEvent event) { timeouts += event == SessionEvent::IdleTimeout ? 1 : 0; });
      recorder->inputActivity();
      delays.clear();
    }
    ~Fixture() {
      recorder.reset();
      countdown = nullptr;
      wl_event_loop_destroy(loop);
    }
    // `seconds` pass and the wall clock is set `step` seconds off meanwhile; then the countdown fires.
    void pass(std::int64_t seconds, std::int64_t step) {
      running += seconds;
      wall += seconds + step;
      // A message on the system bus can end a dispatch before the countdown does.
      const auto fired = [this] { return delays.size() + static_cast<std::size_t>(timeouts); };
      const std::size_t before = fired();
      for (int i = 0; i < 20 && fired() == before; ++i) {
        wl_event_loop_dispatch(loop, 50);
      }
    }

    wl_event_loop* loop = nullptr;
    std::unique_ptr<ScreenActivityRecorder> recorder;
    int timeouts = 0;
  };

} // namespace

ANDROMEDA_TEST(aMinuteWithoutInputIsIdle) {
  Fixture fixture;
  fixture.pass(20, 0);
  CHECK(fixture.timeouts == 0);
  CHECK(delays == std::vector<int>{40'000});
  fixture.pass(40, 0);
  CHECK(fixture.timeouts == 1);
}

ANDROMEDA_TEST(aClockSetBackDoesNotPutIdleOff) {
  Fixture fixture;
  fixture.pass(60, -kHour);
  CHECK(fixture.timeouts == 1);
  CHECK(delays.empty());
}

ANDROMEDA_TEST(aClockSetAheadDoesNotEndAnActiveMinute) {
  Fixture fixture;
  fixture.pass(20, kHour);
  CHECK(fixture.timeouts == 0);
  CHECK(delays == std::vector<int>{40'000});
}

int main() { return RUN_TESTS(); }
