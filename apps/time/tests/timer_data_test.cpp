#include "timer_data.h"

#include <chrono>
#include <cstdio>

using namespace std::chrono_literals;
using State = TimeTimer::State;

namespace {

  int failures = 0;

  void check(bool good, const char* what) {
    if (!good) {
      std::printf("FAIL: %s\n", what);
      ++failures;
    }
  }

} // namespace

int main() {
  // What the shell says: id, name, state, total, left, and the end on both clocks, in ms.
  const auto timers = TimerData::read({
      {1, "Tea", 0, 240'000, 0, 1'000'000, 1'798'000'000'500},
      {2, "", 1, 600'000, 61'000, 0, 0},
      {3, "Rice", 2, 60'000, 0, 900'000, 1'797'999'000'000},
      {4, "of a newer shell", 9, 60'000, 0, 0, 0},
      {5, "no length", 0, 0, 0, 0, 0},
  });
  check(timers.size() == 3, "an unknown state and an empty one are left out");
  const TimeTimer& tea = timers[0];
  check(tea.id == 1 && tea.name == "Tea" && tea.state == State::Running && tea.ends == 1'798'000'000, "a running one");
  check(tea.leftAt(880'000ms) == 120s && tea.share(880'000ms) == 0.5F, "half of it is left");
  check(tea.leftAt(1'000'001ms) == 0ms && tea.share(1'000'001ms) == 0.0F, "nothing is left past its end");
  check(timers[1].leftAt(5'000'000ms) == 61s, "a paused one stands still");
  check(timers[2].leftAt(0ms) == 0ms, "one that ended has nothing left");

  check(TimeTimer::text(4min) == "4:00", "the whole time shows at the start");
  check(TimeTimer::text(371'001ms) == "6:12", "a second that has begun counts");
  check(TimeTimer::text(1ms) == "0:01", "0:00 only shows once it ended");
  check(TimeTimer::text(0ms) == "0:00" && TimeTimer::text(-5s) == "0:00", "the end");
  check(TimeTimer::text(1h + 4min + 9s) == "1:04:09", "an hour and more");

  if (failures == 0) {
    std::puts("PASS");
  }
  return failures == 0 ? 0 : 1;
}
