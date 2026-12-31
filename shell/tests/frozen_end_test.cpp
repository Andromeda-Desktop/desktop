#include "app/frozen_end.h"
#include "tests/test_main.h"

#include <cstdint>
#include <cstdio>
#include <sys/syscall.h>

using andromeda::LoopSample;
using frozen_end::HungTime;

namespace {

  int failures = 0;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "frozen_end_test: %s\n", what);
      ++failures;
    }
  }

  constexpr std::uint64_t kSecond = 1'000'000'000;
  constexpr std::uint64_t kPass = 5 * kSecond;

  LoopSample at(double seconds, char state = 'S', std::int64_t syscall = SYS_futex) {
    return {
        .atNs = kPass + static_cast<std::uint64_t>(seconds * 1e9),
        .state = state,
        .syscall = syscall,
        .userNs = 0,
        .memoryWaitUs = 0
    };
  }

  // Seconds into a pass until it counts as hung, with one look a second from 3 s on; 0: never within a minute. `sample`
  // gives the look at a second, `heldUp` tells whether something else explains the silence then.
  double endsAfter(auto sample, auto heldUp) {
    HungTime hung(frozen_end::kHungNs);
    for (int second = 3; second <= 60; ++second) {
      if (hung.look(kPass, sample(second), heldUp(second))) {
        return second;
      }
    }
    return 0;
  }

  bool never(int /*second*/) { return false; }

} // namespace

TEST_MAIN(frozen_end) {
  const auto deadlock = [](int second) { return at(second); };
  expect(endsAfter(deadlock, never) == 15, "a loop that hangs ends after 15 s");

  const auto endless = [](int second) {
    LoopSample sample = at(second, 'R', -1);
    sample.userNs = static_cast<std::uint64_t>(second) * kSecond;
    return sample;
  };
  expect(endsAfter(endless, never) == 15, "an endless loop ends after 15 s");

  expect(endsAfter([](int second) { return at(second, 'D', -1); }, never) == 0, "a loop that waits for the disk stays");
  expect(
      endsAfter([](int second) { return at(second, 'S', SYS_ioctl); }, never) == 0,
      "a loop that waits for the graphics driver stays"
  );
  expect(endsAfter([](int second) { return at(second, 't', -1); }, never) == 0, "a loop in a debugger stays");
  const auto noMemory = [](int second) {
    LoopSample sample = at(second);
    sample.memoryWaitUs = second * 200'000;
    return sample;
  };
  expect(endsAfter(noMemory, never) == 0, "a loop in a machine out of memory stays");
  expect(endsAfter(deadlock, [](int) { return true; }) == 0, "a loop that waits for a held compositor stays");
  expect(
      endsAfter(deadlock, [](int second) { return second > 5 && second <= 15; }) == 25,
      "a wait for others delays the end by its own length"
  );

  HungTime passes(frozen_end::kHungNs);
  bool ended = false;
  for (int second = 1; second <= 60; ++second) {
    // A new pass every 10 s, each slow.
    ended = passes.look(static_cast<std::uint64_t>(second / 10 + 1), at(second), false) || ended;
  }
  expect(!ended, "slow passes that each end do not add up");

  HungTime slept(frozen_end::kHungNs);
  (void)slept.look(kPass, at(3), false);
  expect(!slept.look(kPass, at(3600), false), "an hour in which the process did not run is no hang");
  expect(!slept.look(kPass, at(3601), false), "nor does it count later");

  return failures == 0 ? 0 : 1;
}
