#include "wayland/presentation_run.h"

#include <cstdio>

int main() {
  constexpr OutputId a{11}, b{23};
  int failures = 0;
  const auto check = [&](bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", what);
      ++failures;
    }
  };

  wayland::PresentationRun run;
  check(!run.missed(), "no feedback is not a clean run");
  run.present({a, 100, 10, 0xffffffffULL}, false);
  check(!run.missed(), "no comparable pair");
  run.present({a, 170, 0, 0x100000000ULL}, false);
  check(run.sequencePairs == 1 && run.missed() == 0, "64-bit sequence wins over refresh guesses");
  run.present({a, 180, 10, 0x100000003ULL}, false);
  check(run.missed() == 2 && run.estimatedPairs == 0, "two skipped refreshes via sequence");
  run.present({b, 280, 10, 0x100000100ULL}, false);
  check(run.mixed && run.unknownPairs == 1 && run.sequenceGaps == 2, "do not bridge outputs");
  run.present({b, 310, 10, 0}, false);
  check(run.estimatedPairs == 1 && run.estimatedGaps == 2, "same-output estimates are separate");
  run.present({b, 1000, 10, 0}, true);
  check(run.estimatedPairs == 1 && run.estimatedGaps == 2, "idle is not missed");
  run.discard(true);
  run.present({b, 1200, 10, 0}, false);
  check(run.stateDiscards == 1 && run.discarded == 0 && !run.missed() && run.knownMisses() == 4, "state-only commit is not a miss");
  run.discard(false);
  run.present({b, 1600, 10, 0}, false);
  check(run.discarded == 1 && !run.missed() && run.knownMisses() == 5, "discard breaks the sample chain");

  run = {};
  run.present({a, 10, 10, 1}, false);
  run.present({OutputId::None, 20, 10, 2}, false);
  run.present({a, 30, 10, 3}, false);
  check(run.missingOutput == 1 && run.unknownPairs == 2 && !run.missed(), "unbound output stays unknown");
  run.present({a, 40, 10, 4}, false);
  check(run.sequencePairs == 1 && run.knownMisses() == 0 && !run.missed(), "a valid pair does not hide incomplete evidence");

  run = {};
  run.present({a, 10, 0, 0}, false);
  run.present({a, 20, 0, 0}, false);
  run.present({a, 30, 10, 7}, false);
  run.present({a, 40, 10, 3}, false);
  run.present({a, 39, 10, 4}, false);
  check(run.untimedPairs == 1 && run.unknownPairs == 3 && !run.missed(),
        "VRR, mode switch and regressing counters do not invent gaps");

  run = {};
  run.present({a, 10, 0, 0}, false);
  run.present({a, 60, 0, 0}, false);
  check(run.untimedPairs == 1 && !run.missed() && run.knownMisses() == 0, "untimed frames prove no gap and hide none");
  run.discard(false);
  check(!run.missed() && run.knownMisses() == 1, "a discard still counts without timing");
  return failures == 0 ? 0 : 1;
}
