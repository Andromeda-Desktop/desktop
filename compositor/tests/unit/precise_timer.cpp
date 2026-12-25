#include "core/precise_timer.h"
#include "check.h"

#include <ctime>

using namespace andromeda;

namespace {

  uint64_t nowNs() {
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<uint64_t>(now.tv_sec) * 1'000'000'000 + static_cast<uint64_t>(now.tv_nsec);
  }

  struct Loop {
    wl_event_loop* loop = wl_event_loop_create();
    int fired = 0;
    ~Loop() { wl_event_loop_destroy(loop); }
    static void count(void* data) { ++static_cast<Loop*>(data)->fired; }
  };

} // namespace

ANDROMEDA_TEST(aPreciseTimerGoesOffOnceAndNotBeforeItsTime) {
  Loop loop;
  PreciseTimer timer(Loop::count, &loop);
  const uint64_t at = nowNs() + 1'300'000;
  CHECK(timer.set(loop.loop, at));
  CHECK_EQ(timer.at(), at);
  wl_event_loop_dispatch(loop.loop, 1000);
  CHECK(nowNs() >= at);
  CHECK_EQ(loop.fired, 1);
  CHECK_EQ(timer.at(), uint64_t{0});
  wl_event_loop_dispatch(loop.loop, 5);
  CHECK_EQ(loop.fired, 1);
}

ANDROMEDA_TEST(aStoppedPreciseTimerStaysSilent) {
  Loop loop;
  PreciseTimer timer(Loop::count, &loop);
  CHECK(timer.set(loop.loop, 0)); // stopping what never ran is nothing
  CHECK(timer.set(loop.loop, nowNs() + 1'000'000));
  CHECK(timer.set(loop.loop, 0));
  wl_event_loop_dispatch(loop.loop, 5);
  CHECK_EQ(loop.fired, 0);
  // A time that has passed goes off at once, and the timer works again after a stop.
  CHECK(timer.set(loop.loop, nowNs() - 1));
  wl_event_loop_dispatch(loop.loop, 1000);
  CHECK_EQ(loop.fired, 1);
}

int main() { return RUN_TESTS(); }
