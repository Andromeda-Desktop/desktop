#include "shell/live_activity/center_pick.h"
#include "tests/test_main.h"

#include <cstdio>
#include <string>

using namespace center_pick;
using namespace std::chrono_literals;

namespace {

  int failures = 0;

  void expect(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", what);
      ++failures;
    }
  }

  CalendarEvent at(std::string id, Clock::time_point start, std::chrono::minutes length = 30min) {
    CalendarEvent event;
    event.id = std::move(id);
    event.title = event.id;
    event.start = start;
    event.end = start + length;
    return event;
  }

  std::vector<WeatherForecastHour> hours(std::initializer_list<int> codes) {
    std::vector<WeatherForecastHour> out;
    for (const int code : codes) {
      WeatherForecastHour hour;
      hour.weatherCode = code;
      out.push_back(hour);
    }
    return out;
  }

} // namespace

TEST_MAIN(center_pick) {
  const Clock::time_point now{std::chrono::sys_days{std::chrono::year{2026} / 12 / 23} + 14h};
  const Clock::time_point dayEnd = now + 10h;

  // What the user left: the most urgent first, and each one makes room when its time is over.
  Left left{.code = now - 1min, .download = now - 1min, .playing = true, .file = true, .weather = true};
  expect(pickLeft(left, now) == LeftFace::Code, "a fresh code is not first");
  left.code = now - 3min;
  expect(pickLeft(left, now) == LeftFace::Download, "an old code kept the pill from a download");
  left.download = now - 6min;
  expect(pickLeft(left, now) == LeftFace::Song, "an old download kept the pill from the song");
  left.playing = false;
  left.paused = now - 2min;
  expect(pickLeft(left, now) == LeftFace::Song, "a song just paused left the pill");
  left.paused = now - 6min;
  expect(pickLeft(left, now) == LeftFace::File, "a song paused long ago kept the pill");
  left.file = false;
  expect(pickLeft(left, now) == LeftFace::Weather, "no file: the weather does not show");
  expect(pickLeft({}, now) == LeftFace::None, "nothing known, yet the pill shows something");

  // One pill for both: the most urgent of all, and the last file rests in it in place of the offers.
  expect(leftFirst(LeftFace::Code, AheadFace::Event, true), "a login code waits behind an event");
  expect(!leftFirst(LeftFace::Download, AheadFace::Event, false), "a download hides an event at hand");
  expect(!leftFirst(LeftFace::Song, AheadFace::Focus, true), "a song hides the Focus that runs");
  expect(leftFirst(LeftFace::Song, AheadFace::Rain, false), "rain takes the pill from the song");
  expect(!leftFirst(LeftFace::File, AheadFace::Rain, false), "the last file hides the rain");
  expect(!leftFirst(LeftFace::File, AheadFace::Busy, false), "the last file hides the meeting that goes on");
  expect(leftFirst(LeftFace::File, AheadFace::FreeTill, false) && leftFirst(LeftFace::File, AheadFace::Focus, false),
         "an offer keeps the pill from the last file");
  expect(!leftFirst(LeftFace::Weather, AheadFace::Focus, false) && !leftFirst(LeftFace::None, AheadFace::Dry, false),
         "nothing was left, yet it goes first");

  // What is ahead.
  const auto dry = hours({1, 1, 1, 1});
  const auto rainSoon = hours({1, 1, 61});
  const auto rainLate = hours({1, 1, 1, 1, 61});
  std::vector<CalendarEvent> events{at("late", now + 3h), at("soon", now + 40min)};
  expect(pickAhead(true, events, 1, rainSoon, now, dayEnd).face == AheadFace::Running, "a plan beat what runs");
  auto ahead = pickAhead(false, events, 1, rainSoon, now, dayEnd);
  expect(ahead.face == AheadFace::Event && ahead.event->id == "soon", "the event at hand does not show");
  events = {at("begun", now - 5min)};
  expect(pickAhead(false, events, 1, dry, now, dayEnd).face == AheadFace::Event, "an event left the pill as it began");

  // A meeting that goes on: busy till its end, never free till the next one.
  events = {at("begun", now - 15min), at("late", now + 3h)};
  auto ongoing = pickAhead(false, events, 1, dry, now, dayEnd);
  expect(ongoing.face == AheadFace::Busy && ongoing.till == now + 15min, "free time offered during a meeting");
  events = {at("next", now + 15min + 60min, 60min), at("overlaps", now + 65min, 20min), at("begun", now - 15min, 90min)};
  ongoing = pickAhead(false, events, 1, dry, now, dayEnd);
  expect(ongoing.face == AheadFace::Busy && ongoing.event->id == "begun" && ongoing.till == now + 135min,
         "meetings that follow each other were not counted as one");
  expect(pickAhead(false, {at("trip", now - 5h, 72h)}, 1, dry, now, dayEnd).face == AheadFace::Dry, "a trip counted as a meeting");
  events = {at("begun", now - 15min)};
  events.front().declined = true;
  expect(pickAhead(false, events, 1, dry, now, dayEnd).face == AheadFace::Dry, "a declined meeting made the user busy");
  events = {at("late", now + 3h)};
  ahead = pickAhead(false, events, 1, rainSoon, now, dayEnd);
  expect(ahead.face == AheadFace::Rain && ahead.hour == 2, "rain within two hours does not show");
  ahead = pickAhead(false, events, 1, rainLate, now, dayEnd);
  expect(ahead.face == AheadFace::FreeTill && ahead.event->id == "late", "the free time before an event does not show");
  ahead = pickAhead(false, {}, 1, rainLate, now, dayEnd);
  expect(ahead.face == AheadFace::WeatherTill && ahead.hour == 4, "how long it stays dry does not show");
  expect(pickAhead(false, {at("tomorrow", now + 20h)}, 1, dry, now, dayEnd).face == AheadFace::Dry,
         "tomorrow's event counted as today's");
  expect(pickAhead(false, {}, 0, {}, now, dayEnd).face == AheadFace::Focus, "nothing known: no Focus offer");
  CalendarEvent declined = at("declined", now + 10min);
  declined.declined = true;
  CalendarEvent allDay = at("holiday", now - 14h, 24h);
  allDay.allDay = true;
  expect(pickAhead(false, {declined, allDay}, 0, {}, now, dayEnd).face == AheadFace::Focus,
         "a declined or all-day event took the pill");

  if (failures == 0) {
    std::puts("center_pick: ok");
  }
  return failures == 0 ? 0 : 1;
}
