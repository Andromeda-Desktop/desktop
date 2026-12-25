#include "server/hang_watch.h"

#include "check.h"

#include <sys/syscall.h>

using andromeda::judgeLoop;
using andromeda::LoopSample;
using andromeda::LoopVerdict;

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

int main() { return RUN_TESTS(); }
