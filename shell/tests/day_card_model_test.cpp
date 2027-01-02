#include "dbus/andromeda/lock_calendar_client.h"
#include "i18n/i18n_service.h"
#include "shell/desktop/cards/day_card_model.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>
#include <cstdlib>
#include <ctime>

namespace {

  using namespace std::chrono;
  using desktop_cards::DayAccount;
  using desktop_cards::dayCard;
  using desktop_cards::DayCardData;
  using desktop_cards::DayInput;
  using desktop_cards::dayNextChange;
  using desktop_cards::DayState;
  using desktop_widgets::WidgetSize;
  using TimePoint = system_clock::time_point;

  void zone(const char* name) {
    setenv("TZ", name, 1);
    tzset();
  }

  TimePoint at(int year, int month, int day, int hour = 0, int minute = 0) {
    std::tm tm{};
    tm.tm_year = year - 1900;
    tm.tm_mon = month - 1;
    tm.tm_mday = day;
    tm.tm_hour = hour;
    tm.tm_min = minute;
    tm.tm_isdst = -1;
    return system_clock::from_time_t(std::mktime(&tm));
  }

  CalendarEvent event(const char* title, TimePoint start, TimePoint end, const char* color = "#c9bcff") {
    CalendarEvent made;
    made.title = title;
    made.calendarName = "Work";
    made.colorHex = color;
    made.start = start;
    made.end = end;
    return made;
  }

  // An all-day event covers whole local days and ends on the day after the last one.
  CalendarEvent allDay(const char* title, int year, int month, int day, int days = 1) {
    CalendarEvent made = event(title, {}, {});
    made.allDay = true;
    made.start = sys_days{std::chrono::year{year} / month / day};
    made.end = made.start + std::chrono::days{days};
    return made;
  }

  // Wednesday, 23 December 2026, 10:09.
  DayInput input(const std::vector<CalendarEvent>& events) {
    DayInput made;
    made.enabled = true;
    made.accounts = {DayAccount{.failed = false, .lastSynced = at(2026, 12, 23, 10, 0), .reason = {}}};
    made.loaded = true;
    made.events = events;
    made.now = at(2026, 12, 23, 10, 9);
    return made;
  }

  std::vector<CalendarEvent> workDay() {
    return {
        event("Lunch with Asha", at(2026, 12, 23, 13), at(2026, 12, 23, 14), "#9fe3c4"),
        event("Design review", at(2026, 12, 23, 10, 30), at(2026, 12, 23, 11, 15)),
        event("Gym", at(2026, 12, 23, 17, 30), at(2026, 12, 23, 18)),
        event("Dentist", at(2026, 12, 24, 9), at(2026, 12, 24, 10), "#ffd9a0"),
    };
  }

  void statesWithoutEvents() {
    DayInput none;
    none.now = at(2026, 12, 23, 10);
    TEST_CHECK(dayCard(none, WidgetSize::Medium).state == DayState::NoAccount);
    TEST_CHECK(dayCard(none, WidgetSize::Medium).notice.button == "Add Account");
    none.enabled = true;
    TEST_CHECK(dayCard(none, WidgetSize::Large).state == DayState::NoAccount);
    TEST_CHECK(!dayNextChange(none, WidgetSize::Large).has_value());

    none.accounts = {DayAccount{}};
    TEST_CHECK(dayCard(none, WidgetSize::Small).state == DayState::Loading);
    // A sync time alone says nothing until its events are read.
    none.accounts = {DayAccount{.failed = false, .lastSynced = at(2026, 12, 23, 9), .reason = {}}};
    TEST_CHECK(dayCard(none, WidgetSize::Small).state == DayState::Loading);
    none.accounts = {DayAccount{.failed = true, .lastSynced = {}, .reason = "The server couldn't be reached"}};
    const DayCardData card = dayCard(none, WidgetSize::Small);
    TEST_CHECK(card.state == DayState::Unavailable);
    TEST_CHECK(card.notice.line == "The server couldn't be reached");
    TEST_CHECK(card.notice.button == "Open Settings");
  }

  void nextEvent() {
    const std::vector<CalendarEvent> events = workDay();
    const DayCardData medium = dayCard(input(events), WidgetSize::Medium);
    TEST_CHECK(medium.state == DayState::Ready);
    TEST_CHECK(medium.caption == "Next, 10:30");
    TEST_CHECK(medium.title == "Design review");
    TEST_CHECK(medium.after == "Then Lunch with Asha, 13:00");
    TEST_CHECK(medium.countdown == "in 21 min");
    TEST_CHECK(medium.stale.empty());
    const DayCardData small = dayCard(input(events), WidgetSize::Small);
    TEST_CHECK(small.weekday == "Wednesday");
    TEST_CHECK(small.dayNumber == "23");
    TEST_CHECK(small.smallTitle == "Design review");
    TEST_CHECK(small.smallWhen == "10:30, in 21 min");
    TEST_CHECK(small.soon);
  }

  void countsDownByTheMinute() {
    const std::vector<CalendarEvent> events = workDay();
    DayInput in = input(events);
    in.now = at(2026, 12, 23, 10, 9) + seconds{20};
    // "in 21 min" becomes "in 20 min" when 20 whole minutes are left.
    TEST_CHECK(dayNextChange(in, WidgetSize::Small) == milliseconds{40'001});
    in.now = at(2026, 12, 23, 8);
    TEST_CHECK(dayCard(in, WidgetSize::Medium).countdown == "3 events");
    TEST_CHECK(dayNextChange(in, WidgetSize::Small) == duration_cast<milliseconds>(hours{1} + minutes{30}) + 1ms);
  }

  void runningAndOverMidnight() {
    std::vector<CalendarEvent> events = workDay();
    DayInput in = input(events);
    in.now = at(2026, 12, 23, 10, 40);
    DayCardData card = dayCard(in, WidgetSize::Medium);
    TEST_CHECK(card.caption == "Until 11:15");
    TEST_CHECK(card.countdown == "now");
    TEST_CHECK(dayCard(in, WidgetSize::Small).smallWhen == "10:30, now");

    const std::vector<CalendarEvent> night = {event("Night shift", at(2026, 12, 22, 22), at(2026, 12, 23, 6))};
    DayInput early = input(night);
    early.now = at(2026, 12, 23, 1);
    card = dayCard(early, WidgetSize::Medium);
    TEST_CHECK(card.title == "Night shift");
    TEST_CHECK(card.countdown == "now");
    // The timeline reaches back to show the part of it that falls on today.
    TEST_CHECK(card.timeline.firstHour == 0);
    TEST_CHECK(card.timeline.lastHour == 24);
    TEST_CHECK(card.timeline.bars.size() == 1);
    TEST_CHECK(card.timeline.bars[0].from == 0.0F);
    TEST_CHECK(card.timeline.bars[0].to == 0.25F);
  }

  void timeline() {
    const std::vector<CalendarEvent> events = workDay();
    DayInput in = input(events);
    const auto line = dayCard(in, WidgetSize::Medium).timeline;
    TEST_CHECK(line.firstHour == 8 && line.lastHour == 20);
    TEST_CHECK(line.bars.size() == 3);
    TEST_CHECK(line.bars[0].from == 150.0F / 720.0F);
    TEST_CHECK(line.now == 129.0F / 720.0F);
    TEST_CHECK(line.hours[0] == "08" && line.hours[2] == "14" && line.hours[4] == "20");
    // The now line moves every three minutes on twelve hours.
    in.now = at(2026, 12, 23, 14, 1);
    TEST_CHECK(dayNextChange(in, WidgetSize::Medium) == duration_cast<milliseconds>(minutes{2}) + 1ms);
    in.hour24 = false;
    TEST_CHECK(dayCard(in, WidgetSize::Medium).timeline.hours[0] == "8 AM");
  }

  void declinedAndAllDay() {
    std::vector<CalendarEvent> events = workDay();
    events[1].declined = true;
    TEST_CHECK(dayCard(input(events), WidgetSize::Medium).title == "Lunch with Asha");

    const std::vector<CalendarEvent> whole = {allDay("Holiday", 2026, 12, 23), allDay("Trip", 2026, 12, 30, 3)};
    const DayCardData card = dayCard(input(whole), WidgetSize::Medium);
    TEST_CHECK(card.caption == "Today");
    TEST_CHECK(card.title == "Holiday");
    TEST_CHECK(card.after == "Trip 30 Dec");
    TEST_CHECK(card.timeline.bars.empty());
    TEST_CHECK(dayCard(input(whole), WidgetSize::Small).smallWhen == "All day");
  }

  void afterTheLastEventAndFreeDays() {
    const std::vector<CalendarEvent> events = workDay();
    DayInput in = input(events);
    in.now = at(2026, 12, 23, 21);
    DayCardData card = dayCard(in, WidgetSize::Medium);
    TEST_CHECK(card.caption == "Tomorrow, 09:00");
    TEST_CHECK(card.title == "Dentist");
    TEST_CHECK(card.countdown == "1 event");
    TEST_CHECK(!card.timeline.now.has_value());

    const std::vector<CalendarEvent> later = {event("Dentist", at(2026, 12, 24, 9), at(2026, 12, 24, 10))};
    card = dayCard(input(later), WidgetSize::Medium);
    TEST_CHECK(card.caption == "Wednesday 23");
    TEST_CHECK(card.title == "The day is yours");
    TEST_CHECK(card.after == "Dentist tomorrow, 09:00");
    TEST_CHECK(card.timeline.now.has_value());
    const DayCardData small = dayCard(input(later), WidgetSize::Small);
    TEST_CHECK(small.smallTitle == "The day is yours");
    TEST_CHECK(small.smallColor.empty());

    const std::vector<CalendarEvent> week = {event("Run", at(2026, 12, 25, 7), at(2026, 12, 25, 8))};
    TEST_CHECK(dayCard(input(week), WidgetSize::Medium).after == "Run Friday, 07:00");
    const std::vector<CalendarEvent> empty;
    card = dayCard(input(empty), WidgetSize::Medium);
    TEST_CHECK(card.title == "The day is yours");
    TEST_CHECK(card.after.empty());
  }

  void staleEvents() {
    const std::vector<CalendarEvent> events = workDay();
    DayInput in = input(events);
    in.accounts = {DayAccount{.failed = true, .lastSynced = at(2026, 12, 23, 7, 5), .reason = "Offline"}};
    TEST_CHECK(dayCard(in, WidgetSize::Medium).stale == "From 07:05");
    TEST_CHECK(dayCard(in, WidgetSize::Medium).title == "Design review");
    in.accounts[0].lastSynced = at(2026, 12, 20, 7, 5);
    TEST_CHECK(dayCard(in, WidgetSize::Large).stale == "From 20 Dec");
  }

  void monthGrid() {
    std::vector<CalendarEvent> events = workDay();
    events.push_back(event("Call", at(2026, 12, 23, 15), at(2026, 12, 23, 16), "#9fe3c4"));
    events.push_back(event("Party", at(2026, 12, 23, 19), at(2026, 12, 23, 20), "#111111"));
    events.push_back(event("Late", at(2026, 12, 23, 22), at(2026, 12, 23, 23), "#222222"));
    DayInput in = input(events);
    DayCardData card = dayCard(in, WidgetSize::Large);
    TEST_CHECK(card.month == "December" && card.year == "2026");
    TEST_CHECK(card.weekdays[0] == "M" && card.weekdays[6] == "S");
    TEST_CHECK(card.cells.size() == 31);
    TEST_CHECK(card.weeks == 5);
    TEST_CHECK(card.cells[0].column == 1 && card.cells[0].row == 0 && card.cells[0].past);
    TEST_CHECK(card.cells[22].today);
    TEST_CHECK(card.cells[22].colors.size() == 3);
    TEST_CHECK(card.cells[22].name == "23 December, 6 events");
    TEST_CHECK(card.cells[22].date == "2026-12-23");
    TEST_CHECK(card.rows.size() == 3);
    TEST_CHECK(card.rows[0].title == "Design review" && card.rows[0].when == "10:30" && card.rows[0].soon);
    TEST_CHECK(card.rows[1].when == "13:00" && !card.rows[1].soon);

    in.firstDayOfWeek = 0;
    card = dayCard(in, WidgetSize::Large);
    TEST_CHECK(card.weekdays[0] == "S" && card.cells[0].column == 2);

    in.now = at(2026, 8, 10, 9);
    in.firstDayOfWeek = 1;
    card = dayCard(in, WidgetSize::Large);
    TEST_CHECK(card.weeks == 6);
    TEST_CHECK(card.rows.size() == 2);
    TEST_CHECK(card.rows[0].when == "23 Dec 10:30");
  }

  void twelveHourClock() {
    const std::vector<CalendarEvent> events = workDay();
    DayInput in = input(events);
    in.hour24 = false;
    TEST_CHECK(dayCard(in, WidgetSize::Medium).caption == "Next, 10:30 AM");
    TEST_CHECK(dayCard(in, WidgetSize::Medium).after == "Then Lunch with Asha, 1:00 PM");
    TEST_CHECK(dayCard(in, WidgetSize::Small).smallWhen == "in 21 min");
  }

  void midnightAcrossClockChanges() {
    zone("Europe/Berlin");
    const std::vector<CalendarEvent> empty;
    DayInput in = input(empty);
    // The night the clocks go forward, that day has 23 hours; going back, 25.
    in.now = at(2026, 3, 29, 0, 30);
    TEST_CHECK(dayNextChange(in, WidgetSize::Large) == duration_cast<milliseconds>(minutes{22 * 60 + 30}) + 1ms);
    in.now = at(2026, 10, 25, 0, 30);
    TEST_CHECK(dayNextChange(in, WidgetSize::Large) == duration_cast<milliseconds>(minutes{24 * 60 + 30}) + 1ms);
    TEST_CHECK(dayCard(in, WidgetSize::Large).cells[24].today);
    zone("UTC");
  }

  void brokenData() {
    std::vector<CalendarEvent> events = {
        event("", at(2026, 12, 23, 12), at(2026, 12, 23, 11), "no-such-colour"),
    };
    const DayCardData card = dayCard(input(events), WidgetSize::Medium);
    TEST_CHECK(card.state == DayState::Ready);
    TEST_CHECK(card.title.empty());
    TEST_CHECK(card.timeline.bars.empty());
  }

  // What the lock screen reads back of Calendar1.Events.
  void eventsFromTheBus() {
    zone("Europe/Berlin");
    const std::vector<CalendarEvent> events = LockCalendarClient::parse(
        R"([{"id":"a","title":"Dentist","start":"2026-07-01T09:30","end":"2026-07-01T10:00","all_day":false,)"
        R"("calendar":"Home","color":"#c9bcff","declined":true},)"
        R"({"id":"b","title":"Trip","start":"2026-12-24","end":"2026-12-26","all_day":true}])"
    );
    TEST_CHECK(events.size() == 2);
    TEST_CHECK(events[0].title == "Dentist" && events[0].calendarName == "Home" && events[0].colorHex == "#c9bcff");
    TEST_CHECK(events[0].declined && !events[0].allDay);
    TEST_CHECK(events[0].start == at(2026, 7, 1, 9, 30) && events[0].end == at(2026, 7, 1, 10, 0));
    TEST_CHECK(events[1].allDay && !events[1].declined);
    TEST_CHECK(events[1].start == at(2026, 12, 24) && events[1].end == at(2026, 12, 26));
    zone("UTC");
  }

} // namespace

TEST_MAIN(day_card_model) {
  zone("UTC");
  eventsFromTheBus();
  i18n::Service::instance().init("en");
  statesWithoutEvents();
  nextEvent();
  countsDownByTheMinute();
  runningAndOverMidnight();
  timeline();
  declinedAndAllDay();
  afterTheLastEventAndFreeDays();
  staleEvents();
  monthGrid();
  twelveHourClock();
  midnightAcrossClockChanges();
  brokenData();
  return 0;
}
