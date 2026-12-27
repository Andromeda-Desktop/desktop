#include "stopwatch.h"

#include <cstdio>
#include <nlohmann/json.hpp>

using namespace std::chrono_literals;
using Moment = Stopwatch::Moment;

namespace {

  int failures = 0;

  void check(bool good, const char* what) {
    if (!good) {
      std::printf("FAIL: %s\n", what);
      ++failures;
    }
  }

  // `boot` after the computer started, which was at 1'000'000 s.
  Moment at(std::chrono::milliseconds boot) {
    return {.computerStart = "first", .boot = boot, .wall = 1'000'000s + boot};
  }

} // namespace

int main() {
  Stopwatch watch;
  check(watch.fresh() && !watch.running() && watch.at(at(5s)) == 0ms, "a new one stands at zero");
  watch.endLap(at(5s));
  check(watch.laps().empty(), "no lap before the start");

  watch.start(at(10s));
  watch.start(at(12s));
  check(watch.running() && !watch.fresh() && watch.at(at(15s)) == 5s, "a second start changes nothing");
  watch.endLap(at(14s));
  watch.endLap(at(17s));
  check(watch.lap(0) == 4s && watch.lap(1) == 3s && watch.lapAt(at(18s)) == 1s, "each lap has its own length");
  check(!watch.extremes().has_value(), "two laps have no fastest");
  watch.pause(at(20s));
  check(!watch.running() && !watch.fresh() && watch.at(at(90s)) == 10s, "paused, it stands still");
  watch.endLap(at(90s));
  check(watch.laps().size() == 2, "no lap while it stands");
  watch.start(at(100s));
  check(watch.at(at(101s)) == 11s && watch.lapAt(at(101s)) == 4s, "it goes on where it stood");
  watch.endLap(at(110s));
  check(watch.extremes() == std::pair<std::size_t, std::size_t>{1, 2}, "the fastest and the slowest of three");

  // Closed and opened again.
  const Stopwatch again = Stopwatch::read(nlohmann::json::parse(watch.save().dump()));
  check(again.running() && again.at(at(3700s)) == watch.at(at(3700s)) && again.laps() == watch.laps(), "it is kept");
  // The computer started again a minute after 110 s: its own clock is at 5 s,
  // the wall's went on.
  const Moment later{.computerStart = "second", .boot = 5s, .wall = 1'000'000s + 170s};
  check(again.at(later) == 80s, "it counts over a restart by the wall's clock");
  const Moment setBack{.computerStart = "second", .boot = 5s, .wall = 900'000s};
  check(again.at(setBack) == 10s && again.lapAt(setBack) == 0ms, "a clock that was set back takes nothing away");

  check(Stopwatch::read({}).fresh() && Stopwatch::read("no").fresh(), "nothing saved is a new one");
  check(Stopwatch::read({{"before", 5}, {"laps", {4, 3}}}).fresh(), "laps that go back are not believed");
  check(Stopwatch::read({{"before", "5"}, {"laps", 1}}).fresh(), "nor are other types");

  Stopwatch same;
  same.start(at(0s));
  for (int i = 1; i <= 250; ++i) {
    same.endLap(at(std::chrono::seconds{i}));
  }
  check(same.laps().size() == Stopwatch::kMostLaps && !same.extremes().has_value(), "a last lap, and none is slowest");
  same.reset();
  check(same.fresh() && same.laps().empty(), "Reset takes it all");

  check(Stopwatch::text(0ms) == "0:00.0" && Stopwatch::text(-1s) == "0:00.0", "zero");
  check(Stopwatch::text(12'499ms) == "0:12.4", "a tenth shows once it is over");
  check(Stopwatch::text(1h + 4min + 9s + 250ms) == "1:04:09.2", "an hour and more");
  check(Stopwatch::seconds(59'999ms) == "0:59", "whole seconds");

  if (failures == 0) {
    std::puts("PASS");
  }
  return failures == 0 ? 0 : 1;
}
