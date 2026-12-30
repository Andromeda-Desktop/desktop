// The rules of the user's alarms: when they are due, through clock changes and other time zones, how they ring, snooze
// and are missed, and how a typed one reads.
#include "alarm/alarm.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>

using namespace std::chrono;
using namespace std::chrono_literals;
using alarms::List;
using alarms::Now;
using alarms::Settings;
using alarms::State;

namespace {

  constexpr std::uint8_t kWeekdays = 0b0111110;

  const time_zone* zone(std::string_view name) { return locate_zone(name); }

  milliseconds at(std::string_view zoneName, local_days day, minutes clock) {
    return zone(zoneName)->to_sys(day + clock, choose::earliest).time_since_epoch();
  }

  // 2026-12-24 is a Thursday.
  constexpr local_days kThursday{2026y / December / 24};
  constexpr std::string_view kHome = "Asia/Kathmandu";

  Now home(local_days day, milliseconds clock) { return {.wall = at(kHome, day, 0min) + clock, .zone = zone(kHome)}; }

  milliseconds next(const Settings& settings, const Now& now) {
    return alarms::occurrence(settings, now.wall, now.zone);
  }

  bool reads(std::string_view text, int minute, std::uint8_t days = 0, std::string_view name = "") {
    const auto typed = alarms::typed(text);
    return typed.has_value() && typed->minute == minute && typed->days == days && typed->name == name;
  }
  bool noTime(std::string_view text) { return !alarms::typed(text).has_value(); }

  void testOccurrence() {
    const Settings once{.minute = 390};
    TEST_CHECK(next(once, home(kThursday, 6h)) == at(kHome, kThursday, 390min));
    TEST_CHECK(next(once, home(kThursday, 390min)) == at(kHome, kThursday + days{1}, 390min));
    const Settings work{.minute = 390, .days = kWeekdays};
    TEST_CHECK(next(work, home(kThursday, 7h)) == at(kHome, kThursday + days{1}, 390min));
    TEST_CHECK(next(work, home(kThursday + days{1}, 7h)) == at(kHome, kThursday + days{4}, 390min));
    const Settings thursdays{.minute = 0, .days = 1U << 4};
    TEST_CHECK(next(thursdays, home(kThursday, 0min)) == at(kHome, kThursday + days{7}, 0min));
    TEST_CHECK(next(thursdays, home(kThursday, -1ms)) == at(kHome, kThursday, 0min));

    // Berlin skips 02:00 to 03:00 on 2027-03-28: 02:30 comes at 03:00. It has 02:30 twice on 2027-10-31: once is
    // enough.
    const Settings night{.minute = 150, .days = alarms::kEveryDay};
    const auto berlin = [](local_days day, minutes clock) {
      return Now{.wall = at("Europe/Berlin", day, clock), .zone = zone("Europe/Berlin")};
    };
    const local_days spring{2027y / March / 28};
    TEST_CHECK(next(night, berlin(spring, 1h)) == at("Europe/Berlin", spring, 3h));
    TEST_CHECK(next(night, berlin(spring, 3h)) == at("Europe/Berlin", spring + days{1}, 150min));
    const local_days autumn{2027y / October / 31};
    TEST_CHECK(next(night, berlin(autumn, 1h)) == at("Europe/Berlin", autumn, 150min));
    TEST_CHECK(next(night, berlin(autumn, 150min)) == at("Europe/Berlin", autumn + days{1}, 150min));
    // Without a time zone database: UTC.
    TEST_CHECK(alarms::occurrence(once, 0ms, nullptr) == 390min);
  }

  void testRing() {
    List list;
    const auto id =
        *list.add({.name = " Wake up ", .minute = 390, .days = kWeekdays, .snooze = 9}, home(kThursday, 6h));
    TEST_CHECK(list.find(id)->name == "Wake up" && list.nextChange() == at(kHome, kThursday, 390min));
    TEST_CHECK(!list.advance(home(kThursday, 389min)).changed);

    auto step = list.advance(home(kThursday, 390min + 20ms));
    TEST_CHECK(step.changed && step.rang == std::vector{id} && step.missed.empty() && list.has(State::Ringing));
    TEST_CHECK(
        list.find(id)->rings == at(kHome, kThursday, 390min)
        && list.find(id)->next == at(kHome, kThursday + days{1}, 390min)
    );
    // The clock is put back a moment: the same alarm does not ring twice.
    TEST_CHECK(list.stop(id) && !list.stop(id));
    TEST_CHECK(
        list.advance(home(kThursday, 389min)).rang.empty() && list.advance(home(kThursday, 391min)).rang.empty()
    );
    TEST_CHECK(list.find(id)->on && list.find(id)->next == at(kHome, kThursday + days{1}, 390min));

    // Snooze, and it rings again; it still says the time it was set for.
    TEST_CHECK(!list.snooze(id, home(kThursday, 391min)));
    (void)list.advance(home(kThursday + days{1}, 390min));
    TEST_CHECK(list.snooze(id, home(kThursday + days{1}, 392min)) && list.has(State::Snoozed));
    TEST_CHECK(list.nextChange() == at(kHome, kThursday + days{1}, 401min));
    TEST_CHECK(list.nextRing() == list.nextChange());
    TEST_CHECK(!list.advance(home(kThursday + days{1}, 400min)).changed);
    step = list.advance(home(kThursday + days{1}, 401min));
    TEST_CHECK(step.rang == std::vector{id} && list.find(id)->rings == at(kHome, kThursday + days{1}, 390min));
    // Stop ends a snooze too.
    TEST_CHECK(list.snooze(id, home(kThursday + days{1}, 402min)) && list.stop(id) && !list.has(State::Snoozed));
  }

  void testUnanswered() {
    List list;
    const auto id = *list.add({.minute = 390, .snooze = 5}, home(kThursday, 6h));
    milliseconds clock = 390min;
    TEST_CHECK(list.advance(home(kThursday, clock)).rang.size() == 1);
    for (int i = 0; i < alarms::kSelfSnoozes; ++i) {
      clock += alarms::kRingFor;
      const auto quiet = list.advance(home(kThursday, clock));
      TEST_CHECK(quiet.quiet == std::vector{id} && quiet.missed.empty() && list.has(State::Snoozed));
      clock += 5min;
      TEST_CHECK(list.advance(home(kThursday, clock)).rang == std::vector{id});
    }
    const auto over = list.advance(home(kThursday, clock + alarms::kRingFor));
    TEST_CHECK(
        over.missed.size() == 1
        && over.missed.front().unanswered
        && over.missed.front().at == at(kHome, kThursday, 390min)
    );
    // It was for one time: off, and it does not come again.
    TEST_CHECK(!list.find(id)->on && !list.nextChange().has_value());

    // Without a snooze it is missed after one round.
    const auto strict = *list.add({.minute = 600, .snooze = 0}, home(kThursday, 9h));
    (void)list.advance(home(kThursday, 10h));
    TEST_CHECK(!list.snooze(strict, home(kThursday, 10h)));
    TEST_CHECK(list.advance(home(kThursday, 10h + alarms::kRingFor)).missed.size() == 1 && !list.find(strict)->on);
  }

  void testMissed() {
    List list;
    const auto daily = *list.add({.name = "Pills", .minute = 480, .days = alarms::kEveryDay}, home(kThursday, 6h));
    const auto once = *list.add({.minute = 500}, home(kThursday, 6h));
    // A little late still rings; the computer woke up just now.
    const auto late = list.advance(home(kThursday, 485min));
    TEST_CHECK(late.rang == std::vector{daily} && late.missed.empty() && list.stop(daily));
    // Off for three days: one line for each alarm, about its last time, and today's is still to come.
    const auto step = list.advance(home(kThursday + days{3}, 7h));
    TEST_CHECK(step.rang.empty() && step.missed.size() == 2);
    TEST_CHECK(step.missed.front().name == "Pills" && step.missed.front().at == at(kHome, kThursday + days{2}, 480min));
    TEST_CHECK(!list.find(once)->on && list.find(daily)->next == at(kHome, kThursday + days{3}, 480min));
    // Off for a day, back two minutes after its time: it rings.
    TEST_CHECK(list.advance(home(kThursday + days{4}, 482min)).rang == std::vector{daily});
    // The computer slept through a snooze.
    TEST_CHECK(list.snooze(daily, home(kThursday + days{4}, 483min)));
    const auto slept = list.advance(home(kThursday + days{4}, 12h));
    TEST_CHECK(
        slept.rang.empty() && slept.missed.size() == 1 && !slept.missed.front().unanswered && list.find(daily)->on
    );
  }

  void testMoves() {
    // It follows the time of day: in Tokyo 06:30 comes 3 h 15 min sooner.
    List list;
    const auto id = *list.add({.minute = 390, .days = alarms::kEveryDay}, home(kThursday, 0min));
    const Now flown{.wall = at(kHome, kThursday, 1h), .zone = zone("Asia/Tokyo")};
    TEST_CHECK(list.advance(flown).changed && list.find(id)->next == at("Asia/Tokyo", kThursday, 390min));

    // A new time answers what rings; a new name does not.
    const Now due{.wall = at("Asia/Tokyo", kThursday, 390min), .zone = zone("Asia/Tokyo")};
    TEST_CHECK(list.advance(due).rang.size() == 1);
    Settings settings = *list.find(id);
    settings.name = "Early";
    TEST_CHECK(list.change(id, settings, due) && list.has(State::Ringing));
    settings.minute = 400;
    TEST_CHECK(list.change(id, settings, due) && !list.has(State::Ringing));
    TEST_CHECK(list.find(id)->next == at("Asia/Tokyo", kThursday, 400min));
    settings.on = false;
    TEST_CHECK(list.change(id, settings, due) && !list.nextChange().has_value());
    settings.minute = 1440;
    TEST_CHECK(!list.change(id, settings, due) && !list.change(99, *list.find(id), due));
    settings = {.minute = 10, .sound = "siren"};
    TEST_CHECK(!list.add(settings, due).has_value());
    while (list.sorted().size() < alarms::kMost) {
      TEST_CHECK(list.add({.minute = 5}, due).has_value());
    }
    TEST_CHECK(!list.add({.minute = 5}, due).has_value() && list.sorted().front().minute == 5);
    TEST_CHECK(list.remove(id) && !list.remove(id));
  }

  void testStore() {
    List list;
    const auto ringing = *list.add(
        {.name = "A \"quoted\" name", .minute = 390, .days = kWeekdays, .snooze = 3, .louder = false, .sound = "bell"},
        home(kThursday, 6h)
    );
    const auto off = *list.add({.minute = 700, .on = false}, home(kThursday, 6h));
    (void)list.advance(home(kThursday, 390min));
    List again = List::restore(list.store(home(kThursday, 391min)));
    TEST_CHECK(again.savedAt() == home(kThursday, 391min).wall && again.sorted().size() == 2);
    const alarms::Alarm& same = *again.find(ringing);
    TEST_CHECK(static_cast<const Settings&>(same) == static_cast<const Settings&>(*list.find(ringing)));
    TEST_CHECK(
        same.state == State::Ringing && same.rings == list.find(ringing)->rings && same.next == list.find(ringing)->next
    );
    TEST_CHECK(!again.find(off)->on && again.find(off)->next == 0ms);
    // The shell was away until it was too late to ring on.
    TEST_CHECK(again.advance(home(kThursday, 9h)).missed.size() == 1);
    // A deleted alarm's id does not come back.
    TEST_CHECK(again.remove(off) && *again.add({.minute = 1}, home(kThursday, 9h)) > off);
    TEST_CHECK(List::restore("").sorted().empty() && List::restore("{broken").sorted().empty());
    TEST_CHECK(List::restore(R"({"alarms":[{"id":1,"minute":5000,"days":0,"on":true}]})").sorted().empty());
    // One that cannot be read does not take the others with it.
    TEST_CHECK(
        List::restore(R"({"alarms":[{"id":1,"minute":"six"},{"id":2,"minute":390,"days":0,"on":true}]})").find(2)
        != nullptr
    );
  }

  void testTyped() {
    TEST_CHECK(reads("6:30", 390) && reads("06:30", 390) && reads("18:15 Gym", 1095, 0, "Gym") && reads("7", 420));
    TEST_CHECK(
        reads("7am", 420) && reads("7 PM", 1140) && reads("12am", 0) && reads("12:05pm", 725) && reads("12 pm", 720)
    );
    TEST_CHECK(reads("6:30 mon-fri Wake up", 390, kWeekdays, "Wake up") && reads("9:30 sat,sun", 570, 0b1000001));
    TEST_CHECK(reads("9 daily", 540, alarms::kEveryDay) && reads("8 fri-mon Late", 480, 0b1100011, "Late"));
    TEST_CHECK(
        reads("9 Monthly report", 540, 0, "Monthly report")
        && reads("9 Friday", 540, 1U << 5)
        && reads("9 so what", 540, 0, "so what")
    );
    TEST_CHECK(
        noTime("")
        && noTime("tea")
        && noTime("25:00")
        && noTime("6:3")
        && noTime("6:60")
        && noTime("13pm")
        && noTime("0am")
    );
    TEST_CHECK(
        alarms::clockText(5) == "00:05" && alarms::dayWords(0b1000001) == (std::vector<std::string>{"sun", "sat"})
    );
  }

} // namespace

TEST_MAIN(alarm) {
  testOccurrence();
  testRing();
  testUnanswered();
  testMissed();
  testMoves();
  testStore();
  testTyped();
  TEST_CHECK(alarms::loudness({.louder = false}, 0ms) == 1.0F && alarms::loudness({}, 0ms) < 0.05F);
  TEST_CHECK(
      alarms::loudness({}, 30s) > 0.1F && alarms::loudness({}, 30s) < 0.5F && alarms::loudness({}, 5min) == 1.0F
  );
  return 0;
}
