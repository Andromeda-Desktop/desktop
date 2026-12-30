// The rules of the user's timers: how a typed time reads, and that a timer keeps its time through pause, sleep, a set
// clock, a crash and a restart.
#include "countdown/countdown.h"

#include "i18n/i18n_service.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>
#include <string>
#include <string_view>

using namespace std::chrono_literals;
using countdown::Clock;
using countdown::List;
using countdown::State;

namespace {

  bool reads(std::string_view text, std::chrono::milliseconds total, std::string_view name = "") {
    const auto typed = countdown::typed(text, "timer");
    return typed.has_value() && typed->total == total && typed->name == name;
  }
  bool noTime(std::string_view text) { return !countdown::typed(text, "timer").has_value(); }

  Clock later(const Clock& clock, std::chrono::milliseconds by) { return {.boot = clock.boot + by, .wall = clock.wall + by}; }

  constexpr Clock kStart{.boot = 1h, .wall = std::chrono::hours(480000)};

} // namespace

TEST_MAIN(countdown) {
  i18n::Service::instance().init("en");

  // Typed times.
  TEST_CHECK(reads("timer 10", 10min) && reads("Timer 10 Green tea", 10min, "Green tea"));
  TEST_CHECK(reads("10 min", 10min) && reads("10min", 10min) && reads(" 10 minutes ", 10min));
  TEST_CHECK(reads("5 minute timer for the oven", 5min, "the oven") && reads("set a timer for 5 minutes", 5min));
  TEST_CHECK(reads("tea timer 10", 10min, "tea") && reads("timer pasta 12 min", 12min, "pasta"));
  TEST_CHECK(reads("1h 20", 80min) && reads("1h20", 80min) && reads("1h20m", 80min) && reads("1 hour 20 min", 80min));
  TEST_CHECK(reads("90 sec", 90s) && reads("timer 90s", 90s) && reads("timer 1:30", 90s) && reads("timer 1:20:00", 80min));
  TEST_CHECK(reads("1.5h", 90min) && reads("1,5 h", 90min) && reads("timer 5m 30", 5min + 30s));
  TEST_CHECK(reads("timer 10 min 2 eggs", 10min, "2 eggs"));
  // The English word works beside the user's own.
  TEST_CHECK(countdown::typed("minuteur 10", "Minuteur").has_value() && countdown::typed("timer 10", "Minuteur").has_value());
  // A number, a length, a sum and a time out of range are none.
  for (const auto* none : {"", "10", "5 m", "10 s", "1:30", "2 hours in minutes", "1 h + 20 min", "10 min * 3", "10x", "timer",
                           "timer tea", "timer 0", "timer 25h", "timer 1:75", "minute 10", "ten min", "10 %",
                           // A name needs the word, or a plain search would offer a timer.
                           "10 min tea", "10 minutes for tea", "5 min walk", "1 hour photo", "30 sec to mars"}) {
    TEST_CHECK(noTime(none));
  }
  TEST_CHECK(countdown::asksForTimers(" Tim", "timer") && countdown::asksForTimers("timers", "timer"));
  TEST_CHECK(!countdown::asksForTimers("ti", "timer") && !countdown::asksForTimers("time zone", "timer"));

  // The clock rounds up: the full time at the start, zero only at the end.
  TEST_CHECK(countdown::clockText(10min) == "10:00" && countdown::clockText(9min + 59s + 1ms) == "10:00");
  TEST_CHECK(countdown::clockText(1ms) == "0:01" && countdown::clockText(0ms) == "0:00");
  TEST_CHECK(countdown::clockText(1h + 4min + 30s) == "1h 04" && countdown::clockText(1h) == "1h 00");
  TEST_CHECK(countdown::lengthText(80min) == "1 hour 20 minutes" && countdown::lengthText(90s) == "1 minute 30 seconds");

  // Sleep passes on the boot clock, so it counts; a paused timer stands still through it.
  List list;
  const auto tea = *list.start(10min, " Tea\n", kStart);
  const auto wash = *list.start(40min, "", kStart);
  TEST_CHECK(list.find(tea)->name == "Tea");
  TEST_CHECK(list.pause(wash, later(kStart, 5min)) && !list.pause(wash, later(kStart, 5min)));
  TEST_CHECK(countdown::left(*list.find(wash), later(kStart, 9h)) == 35min);
  TEST_CHECK(*list.nextEnd() == kStart.boot + 10min);
  TEST_CHECK(list.expire(later(kStart, 10min - 1ms)).empty());
  const Clock awake = later(kStart, 25min);
  TEST_CHECK(!list.pause(tea, awake)); // over, though nothing looked yet
  TEST_CHECK(list.expire(awake) == std::vector{tea} && list.expire(awake).empty());
  TEST_CHECK(list.find(tea)->state == State::Done && countdown::late(*list.find(tea), awake) == 15min);
  TEST_CHECK(list.sorted().front().id == tea && !list.nextEnd().has_value());
  // One more minute counts from now, not from when it ended.
  TEST_CHECK(list.add(tea, 1min, awake) && countdown::left(*list.find(tea), awake) == 1min);
  TEST_CHECK(list.resume(wash, awake) && *list.nextEnd() == awake.boot + 1min);
  TEST_CHECK(list.find(wash)->end.wall == awake.wall + 35min);
  TEST_CHECK(list.add(wash, 1min, awake) && countdown::left(*list.find(wash), awake) == 36min && list.find(wash)->total == 41min);
  TEST_CHECK(!list.add(wash, 24h, awake));

  // A set wall clock moves the end time shown, not the time left.
  Clock set = later(awake, 10s);
  set.wall -= 1h;
  TEST_CHECK(!list.followWallClock(later(awake, 10s)) && list.followWallClock(set) && !list.followWallClock(set));
  TEST_CHECK(list.find(tea)->end.wall == set.wall + 50s && countdown::left(*list.find(tea), set) == 50s);

  // A crash: the same boot, the same ends, also when the wall clock was set meanwhile.
  Clock back = later(set, 20s);
  back.wall += 3h;
  List same = List::restore(list.store("boot-1"), "boot-1", back);
  TEST_CHECK(countdown::left(*same.find(tea), back) == 30s && same.find(tea)->name == "Tea");

  // A restart: a new boot clock, so the time of day says what is left. One that ended meanwhile is late by its own end.
  const Clock booted{.boot = 30s, .wall = set.wall + 10min};
  List next = List::restore(list.store("boot-1"), "boot-2", booted);
  TEST_CHECK(next.expire(booted) == std::vector{tea});
  TEST_CHECK(countdown::late(*next.find(tea), booted) == 9min + 10s);
  TEST_CHECK(countdown::left(*next.find(wash), booted) == 25min + 50s);
  // It stays unanswered through another one.
  next = List::restore(next.store("boot-2"), "boot-3", later(booted, 1min));
  TEST_CHECK(next.find(tea)->state == State::Done && next.expire(later(booted, 1min)).empty());
  // New ones get new ids.
  TEST_CHECK(*next.start(1min, "", booted) > wash);
  // A computer that lost its time of day never leaves more than the timer had.
  next = List::restore(list.store("boot-1"), "boot-2", {.boot = 30s, .wall = 0ms});
  TEST_CHECK(countdown::left(*next.find(wash), {.boot = 30s, .wall = 0ms}) == 41min);
  // A paused one keeps what was left.
  TEST_CHECK(list.pause(wash, set));
  next = List::restore(list.store("boot-1"), "boot-2", booted);
  TEST_CHECK(next.find(wash)->state == State::Paused && next.find(wash)->left == 35min + 50s);

  // Nothing set, nothing kept; a damaged file is no timer.
  TEST_CHECK(list.stop(tea) && list.stop(wash) && !list.stop(wash) && list.store("boot-1").empty());
  for (const auto* bad : {"", "x", "{}", R"({"boot":"a","timers":[{"id":1}]})", R"({"boot":1,"timers":[]})"}) {
    TEST_CHECK(List::restore(bad, "a", kStart).empty());
  }

  // Limits: the count, the length and a name cut at a whole character.
  List full;
  for (std::size_t i = 0; i < countdown::kMostAtOnce; ++i) {
    TEST_CHECK(full.start(1min, "", kStart).has_value());
  }
  TEST_CHECK(!full.start(1min, "", kStart).has_value());
  List named;
  std::string longName;
  for (int i = 0; i < 80; ++i) {
    longName += "é";
  }
  TEST_CHECK(named.find(*named.start(1min, longName, kStart))->name.size() == countdown::kLongestName * 2);
  TEST_CHECK(!named.start(0s, "", kStart).has_value() && !named.start(25h, "", kStart).has_value());
  return 0;
}
