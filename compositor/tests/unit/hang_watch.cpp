#include "server/hang_watch.h"

#include "check.h"

#include <algorithm>
#include <sys/syscall.h>

using andromeda::judgeLoop;
using andromeda::LoopSample;
using andromeda::LoopVerdict;
using andromeda::SubmitWatch;

namespace {

  constexpr LoopSample kBefore{
      .atNs = 1'000'000'000, .state = 'S', .syscall = SYS_futex, .userNs = 0, .memoryWaitUs = 0
  };

  LoopSample halfASecondLater(char state, std::int64_t syscall, std::uint64_t userMs, std::int64_t memoryWaitMs) {
    return {
        .atNs = kBefore.atNs + 500'000'000,
        .state = state,
        .syscall = syscall,
        .userNs = userMs * 1'000'000,
        .memoryWaitUs = memoryWaitMs * 1000,
    };
  }

  // Seconds until a submit that never returns counts as stuck, looked at as often as the watchdog ticks. All work waits
  // for memory in the first `shortFor` seconds.
  double stuckAfter(double shortFor, bool counted = true) {
    constexpr std::uint64_t kSinceNs = 5'000'000'000;
    constexpr std::uint64_t kTickNs = 2'500'000'000;
    SubmitWatch watch;
    for (std::uint64_t atNs = 0; atNs <= 1'000'000'000'000; atNs += kTickNs) {
      const double seconds = static_cast<double>(atNs) / 1e9;
      const auto waitUs = static_cast<std::int64_t>(std::min(seconds, shortFor) * 1e6);
      if (watch.look(kSinceNs, kSinceNs + atNs, counted ? waitUs : -1)) {
        return seconds;
      }
    }
    return 0.0;
  }

} // namespace

ANDROMEDA_TEST(aDeadlockOrAnEndlessLoopIsHung) {
  CHECK(judgeLoop(kBefore, halfASecondLater('S', SYS_futex, 0, 0)) == LoopVerdict::Hung);
  CHECK(judgeLoop(kBefore, halfASecondLater('R', -1, 490, 0)) == LoopVerdict::Hung);
}

ANDROMEDA_TEST(aWaitInTheKernelIsNotHung) {
  CHECK(judgeLoop(kBefore, halfASecondLater('D', -1, 0, 0)) == LoopVerdict::Waiting);
  CHECK(judgeLoop(kBefore, halfASecondLater('S', SYS_ioctl, 0, 0)) == LoopVerdict::Waiting);
  // The kernel frees memory on the loop's own time, or other work holds the processors.
  CHECK(judgeLoop(kBefore, halfASecondLater('R', -1, 10, 0)) == LoopVerdict::Waiting);
}

ANDROMEDA_TEST(aMachineOutOfMemoryIsNotHung) {
  CHECK(judgeLoop(kBefore, halfASecondLater('S', SYS_futex, 0, 100)) == LoopVerdict::Waiting);
  // The line is 1/20 of the time: 25 of 500 ms.
  CHECK(judgeLoop(kBefore, halfASecondLater('S', SYS_futex, 0, 25)) == LoopVerdict::Waiting);
  CHECK(judgeLoop(kBefore, halfASecondLater('S', SYS_futex, 0, 24)) == LoopVerdict::Hung);
  CHECK(judgeLoop(kBefore, halfASecondLater('R', -1, 490, 24)) == LoopVerdict::Hung);
}

ANDROMEDA_TEST(aLookThatSawNothingIsNotAHang) {
  CHECK(judgeLoop(kBefore, halfASecondLater('?', -1, 0, 0)) == LoopVerdict::Waiting);
  LoopSample unseen = kBefore;
  unseen.state = '?';
  CHECK(judgeLoop(unseen, halfASecondLater('S', SYS_futex, 0, 0)) == LoopVerdict::Waiting);
  CHECK(judgeLoop(kBefore, halfASecondLater('S', -1, 0, 0)) == LoopVerdict::Waiting);
}

ANDROMEDA_TEST(aKernelWithoutPressureDataStillFindsAHang) {
  LoopSample before = kBefore;
  before.memoryWaitUs = -1;
  LoopSample after = halfASecondLater('S', SYS_futex, 0, 0);
  after.memoryWaitUs = -1;
  CHECK(judgeLoop(before, after) == LoopVerdict::Hung);
}

ANDROMEDA_TEST(aSubmitThatNeverReturnsIsStuckAfterHalfAMinute) {
  CHECK_EQ(stuckAfter(0.0), 30.0);
  CHECK_EQ(stuckAfter(0.0, false), 30.0); // a kernel without the count
}

ANDROMEDA_TEST(aShortageDelaysTheRestartByItsOwnLengthOnly) {
  CHECK_EQ(stuckAfter(20.0), 50.0);
  CHECK_EQ(stuckAfter(60.0), 90.0);
}

ANDROMEDA_TEST(aShortageThatNeverEndsDoesNotHoldTheScreenForGood) { CHECK_EQ(stuckAfter(1000.0), 120.0); }

ANDROMEDA_TEST(theNextSubmitStartsFromZero) {
  SubmitWatch watch;
  CHECK(!watch.look(1'000'000'000, 2'000'000'000, 0));
  CHECK(!watch.look(1'000'000'000, 30'000'000'000, 0));
  CHECK(!watch.look(30'000'000'000, 32'000'000'000, 0));
  CHECK(!watch.look(0, 40'000'000'000, -1));
  CHECK(!watch.look(41'000'000'000, 42'000'000'000, 0));
  CHECK(!watch.look(41'000'000'000, 60'000'000'000, 0));
  CHECK(watch.look(41'000'000'000, 73'000'000'000, 0));
}

int main() { return RUN_TESTS(); }
