#include "calendar/event_edit.h"
#include "calendar/ical_parser.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <chrono>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// What a person sees before and after an edit, read back with the calendar's own parser.

namespace {

  using namespace std::chrono;
  using calendar::changeEvent;
  using calendar::EditScope;
  using calendar::EditStatus;
  using calendar::EventDraft;
  using calendar::newEventText;
  using calendar::readEvent;
  using calendar::removeEvent;
  using calendar::TextEdit;
  using calendar::TimePoint;

  const TimePoint kNow = sys_days{2026y / December / 24} + 12h;
  const std::string kId = "event-1";
  constexpr std::string_view kKathmandu = "Asia/Kathmandu";
  constexpr std::string_view kNewYork = "America/New_York";

  local_seconds wall(year_month_day day, seconds time = 0s) { return local_days{day} + time; }

  // The empty name is a floating time, which this computer takes in its own zone.
  const time_zone* zoneOf(std::string_view zone) { return zone.empty() ? current_zone() : locate_zone(zone); }

  TimePoint at(local_seconds time, std::string_view zone) { return zoneOf(zone)->to_sys(time, choose::earliest); }

  std::vector<CalendarEvent> read(const std::vector<std::string>& files) {
    std::vector<CalendarEvent> out;
    for (const std::string& file : files) {
      calendar::ICalParseControl control;
      auto parsed = calendar::parseICalEvents(file, kNow - days{400}, kNow + days{900}, control);
      TEST_CHECK(parsed.status == calendar::ICalParseStatus::Complete);
      out.insert(out.end(), parsed.events.begin(), parsed.events.end());
    }
    std::ranges::sort(out, {}, &CalendarEvent::start);
    return out;
  }

  std::vector<TimePoint> starts(const std::vector<CalendarEvent>& events) {
    std::vector<TimePoint> out;
    std::ranges::transform(events, std::back_inserter(out), &CalendarEvent::start);
    return out;
  }

  std::vector<TimePoint> starts(const std::string& file) { return starts(read({file})); }

  EventDraft meeting(year_month_day day, seconds time, std::string_view zone, std::string rule = {}) {
    return {
        .title = "Review",
        .start = wall(day, time),
        .end = wall(day, time + 1h),
        .timeZone = std::string{zone},
        .rule = std::move(rule),
    };
  }

  std::string made(const EventDraft& draft) {
    const TextEdit edit = newEventText(draft, kId, kNow);
    TEST_CHECK(edit.status == EditStatus::Done);
    TEST_CHECK(edit.text.has_value());
    return *edit.text;
  }

  TextEdit change(const std::string& file, TimePoint occurrence, EditScope scope, auto&& apply) {
    auto draft = readEvent(file, kId, occurrence);
    TEST_CHECK(draft.has_value());
    apply(*draft);
    return changeEvent(file, kId, occurrence, scope, *draft, "later-1", kNow);
  }

  void move(EventDraft& draft, seconds by) {
    draft.start += by;
    draft.end += by;
  }

  void testNewEvent() {
    EventDraft draft = meeting(2026y / December / 25, 13h, kKathmandu);
    draft.title = "Lunch, with Priya; \\o/ \u0928\u092e\u0938\u094d\u0924\u0947";
    draft.location = "Patan, near the square";
    draft.notes = "First line\nSecond line, with a comma\n" + std::string(200, 'x');
    draft.reminderLeadSeconds = {0, 600, 86400};
    const std::string file = made(draft);
    const auto events = read({file});
    TEST_CHECK(events.size() == 1);
    TEST_CHECK(events[0].start == TimePoint{sys_days{2026y / December / 25} + 7h + 15min});
    TEST_CHECK(events[0].end - events[0].start == 1h);
    TEST_CHECK(events[0].title == draft.title);
    TEST_CHECK(events[0].location == draft.location);
    TEST_CHECK(events[0].reminderLeadSeconds == draft.reminderLeadSeconds);
    TEST_CHECK(!events[0].occurrence.has_value());
    TEST_CHECK(readEvent(file, kId, std::nullopt) == draft);

    // "No reminder" is not the same as "the usual one".
    draft.reminderLeadSeconds = std::vector<std::int32_t>{};
    TEST_CHECK(read({made(draft)})[0].reminderLeadSeconds == std::vector<std::int32_t>{});
    draft.reminderLeadSeconds.reset();
    TEST_CHECK(!read({made(draft)})[0].reminderLeadSeconds.has_value());

    for (const std::string zone : {"", "UTC"}) {
      draft.timeZone = zone;
      TEST_CHECK(readEvent(made(draft), kId, std::nullopt) == draft);
    }
    draft.timeZone = "Nowhere/Land";
    TEST_CHECK(newEventText(draft, kId, kNow).status == EditStatus::Invalid);
    draft.timeZone = kKathmandu;
    draft.end = draft.start - 1min;
    TEST_CHECK(newEventText(draft, kId, kNow).status == EditStatus::Invalid);
    draft.end = draft.start;
    draft.rule = "FREQ=SOMETIMES";
    TEST_CHECK(newEventText(draft, kId, kNow).status == EditStatus::Invalid);
  }

  void testAllDay() {
    const EventDraft trip{
        .title = "Pokhara", .allDay = true, .start = wall(2027y / January / 1), .end = wall(2027y / January / 4)
    };
    const std::string file = made(trip);
    TEST_CHECK(file.contains("DTSTART;VALUE=DATE:20270101"));
    TEST_CHECK(file.contains("DTEND;VALUE=DATE:20270104"));
    TEST_CHECK(read({file})[0].allDay);
    TEST_CHECK(readEvent(file, kId, std::nullopt) == trip);

    EventDraft birthday{
        .title = "Dad's birthday",
        .allDay = true,
        .start = wall(2026y / January / 28),
        .end = wall(2026y / January / 29),
        .rule = "FREQ=YEARLY",
    };
    const std::string yearly = made(birthday);
    const auto before = read({yearly});
    TEST_CHECK(before.size() == 4);
    const auto later = change(yearly, *before[1].occurrence, EditScope::ThisAndLater, [](EventDraft& d) {
      move(d, days{1});
      d.title = "Dad";
    });
    TEST_CHECK(later.status == EditStatus::Done);
    const auto after = read({*later.text, later.laterText});
    TEST_CHECK(after.size() == 4);
    TEST_CHECK(after[0].start == before[0].start);
    TEST_CHECK(after[0].title == "Dad's birthday");
    TEST_CHECK(after[1].title == "Dad");
    TEST_CHECK(after[1].start - before[1].start == 24h);
    TEST_CHECK(after[3].title == "Dad");
    TEST_CHECK(after[3].allDay);
    // To a time of day and back.
    const auto timed = change(yearly, *before[1].occurrence, EditScope::All, [](EventDraft& d) {
      d.allDay = false;
      d.timeZone = kKathmandu;
      d.start += 18h;
      d.end = d.start + 2h;
    });
    TEST_CHECK(timed.status == EditStatus::Done);
    TEST_CHECK(starts(*timed.text)[1] == at(wall(2027y / January / 28, 18h), kKathmandu));
    const auto dated = change(*timed.text, starts(*timed.text)[1], EditScope::All, [](EventDraft& d) {
      d.allDay = true;
      d.timeZone.clear();
      d.start = wall(2027y / January / 28);
      d.end = d.start + days{1};
    });
    TEST_CHECK(starts(*dated.text) == starts(before));
  }

  // Every rule in every zone, every kind of edit: the days that the edit did not name stay, the others move with the
  // clock on the wall, also over the change to summer time.
  void testEverySeries() {
    const std::vector<std::pair<std::string, year_month_day>> rules{
        {"FREQ=DAILY;COUNT=12", 2027y / March / 9},
        {"FREQ=DAILY;INTERVAL=3;UNTIL=20270410T235959Z", 2027y / March / 1},
        {"FREQ=WEEKLY", 2027y / February / 25},
        {"FREQ=WEEKLY;BYDAY=TH;COUNT=9", 2027y / February / 25},
        {"FREQ=WEEKLY;INTERVAL=2;BYDAY=TH", 2027y / February / 25},
        {"FREQ=WEEKLY;BYDAY=MO,TU,WE,TH,FR", 2027y / March / 1},
        {"FREQ=MONTHLY", 2026y / October / 15},
        {"FREQ=MONTHLY;BYMONTHDAY=15;COUNT=11", 2026y / October / 15},
        {"FREQ=MONTHLY;BYDAY=2TU", 2026y / October / 13},
    };
    for (const std::string_view zone :
         {kKathmandu, kNewYork, std::string_view{"Europe/London"}, std::string_view{"UTC"}, std::string_view{}}) {
      for (const auto& [rule, day] : rules) {
        const std::string file = made(meeting(day, 9h + 30min, zone, rule));
        const auto all = starts(file);
        TEST_CHECK(all.size() >= 9);
        const TimePoint edited = all[4];
        const auto shifted = [&](TimePoint t, seconds by) {
          return at(floor<seconds>(zoneOf(zone)->to_local(t)) + by, zone);
        };
        const auto expect = [&](const TextEdit& edit, auto&& wanted, const char* what) {
          std::vector<TimePoint> expected;
          for (std::size_t i = 0; i < all.size(); ++i) {
            if (const std::optional<TimePoint> t = wanted(i); t.has_value()) {
              expected.push_back(*t);
            }
          }
          std::vector<std::string> files;
          if (edit.text.has_value()) {
            files.push_back(*edit.text);
          }
          if (!edit.laterText.empty()) {
            files.push_back(edit.laterText);
          }
          const auto seen = starts(read(files));
          if (edit.status != EditStatus::Done || seen != expected) {
            std::println(
                stderr, "{} {} in {}: status {}, {} of {}", what, rule, zone, static_cast<int>(edit.status),
                seen.size(), expected.size()
            );
            for (const std::string& text : files) {
              std::println(stderr, "{}", text);
            }
          }
          TEST_CHECK(edit.status == EditStatus::Done);
          TEST_CHECK(seen == expected);
        };
        // The window cuts endless series, so a shift stays small.
        const seconds by = 75min;
        expect(
            change(file, edited, EditScope::This, [&](EventDraft& d) { move(d, by); }),
            [&](std::size_t i) { return std::optional{i == 4 ? shifted(all[i], by) : all[i]}; }, "move one"
        );
        expect(
            change(file, edited, EditScope::ThisAndLater, [&](EventDraft& d) { move(d, by); }),
            [&](std::size_t i) { return std::optional{i >= 4 ? shifted(all[i], by) : all[i]}; }, "move later"
        );
        expect(
            change(file, edited, EditScope::All, [&](EventDraft& d) { move(d, by); }),
            [&](std::size_t i) { return std::optional{shifted(all[i], by)}; }, "move all"
        );
        expect(
            removeEvent(file, kId, edited, EditScope::This, kNow),
            [&](std::size_t i) { return i == 4 ? std::nullopt : std::optional{all[i]}; }, "remove one"
        );
        expect(
            removeEvent(file, kId, edited, EditScope::ThisAndLater, kNow),
            [&](std::size_t i) { return i >= 4 ? std::nullopt : std::optional{all[i]}; }, "remove later"
        );
        TEST_CHECK(!removeEvent(file, kId, edited, EditScope::All, kNow).text.has_value());

        // One removed, one moved, then the whole series moves: both stay as they were changed.
        std::string changed = *removeEvent(file, kId, all[2], EditScope::This, kNow).text;
        changed = *change(changed, all[6], EditScope::This, [](EventDraft& d) { move(d, 3h); }).text;
        changed = *change(changed, all[7], EditScope::This, [](EventDraft& d) { d.title = "Budget"; }).text;
        const auto wanted = [&](std::size_t i, std::size_t from) -> std::optional<TimePoint> {
          return i == 2   ? std::nullopt
              : i == 6    ? std::optional{shifted(all[i], 3h)}
              : i >= from ? std::optional{shifted(all[i], by)}
                          : std::optional{all[i]};
        };
        const auto everything = change(changed, edited, EditScope::All, [&](EventDraft& d) {
          move(d, by);
          d.title = "Planning";
        });
        expect(everything, [&](std::size_t i) { return wanted(i, 0); }, "move all but the moved one");
        const auto titles = read({*everything.text});
        TEST_CHECK(std::ranges::count(titles, "Budget", &CalendarEvent::title) == 1);
        TEST_CHECK(std::ranges::count(titles, "Review", &CalendarEvent::title) == 0);
        expect(
            change(changed, edited, EditScope::ThisAndLater, [&](EventDraft& d) { move(d, by); }),
            [&](std::size_t i) { return wanted(i, 4); }, "move later but the moved one"
        );
        // Seen from the moved one, a new title for all or for the later ones moves nothing.
        for (const EditScope scope : {EditScope::All, EditScope::ThisAndLater}) {
          const auto renamed = change(changed, all[6], scope, [](EventDraft& d) { d.title = "Planning"; });
          expect(renamed, [&](std::size_t i) { return wanted(i, all.size()); }, "rename from the moved one");
          std::vector<std::string> files{*renamed.text};
          if (!renamed.laterText.empty()) {
            files.push_back(renamed.laterText);
          }
          const auto named = read(files);
          const auto moved = std::ranges::find(named, shifted(all[6], 3h), &CalendarEvent::start);
          TEST_CHECK(moved != named.end() && moved->title == "Planning");
          TEST_CHECK(std::ranges::count(named, "Budget", &CalendarEvent::title) == 1);
        }
        // Moved with all from the one with its own title, that one keeps the title.
        const auto fromBudget = change(changed, all[7], EditScope::All, [&](EventDraft& d) { move(d, by); });
        expect(fromBudget, [&](std::size_t i) { return wanted(i, 0); }, "move all from the renamed one");
        TEST_CHECK(std::ranges::count(read({*fromBudget.text}), "Budget", &CalendarEvent::title) == 1);
        // The moved one is still that occurrence: it can go back, and away.
        expect(
            change(changed, all[6], EditScope::This, [](EventDraft& d) { move(d, -3h); }),
            [&](std::size_t i) { return i == 2 ? std::nullopt : std::optional{all[i]}; }, "move one back"
        );
        expect(
            removeEvent(changed, kId, all[6], EditScope::This, kNow),
            [&](std::size_t i) { return i == 2 || i == 6 ? std::nullopt : std::optional{all[i]}; },
            "remove the moved one"
        );
      }
    }
  }

  void testOtherDay() {
    const auto thursdays = made(meeting(2027y / January / 7, 16h, kKathmandu, "FREQ=WEEKLY;BYDAY=TH;COUNT=6"));
    const auto all = starts(thursdays);
    const auto friday = change(thursdays, all[2], EditScope::All, [](EventDraft& d) { move(d, days{1}); });
    TEST_CHECK(friday.status == EditStatus::Done);
    TEST_CHECK(friday.text->contains("BYDAY=FR"));
    const auto moved = starts(*friday.text);
    TEST_CHECK(moved.size() == 6);
    TEST_CHECK(moved[0] - all[0] == 24h);
    TEST_CHECK(moved[5] - all[5] == 24h);

    const auto monthly = made(meeting(2027y / January / 15, 16h, kKathmandu, "FREQ=MONTHLY;BYMONTHDAY=15;COUNT=4"));
    const auto twentieth =
        change(monthly, starts(monthly)[1], EditScope::ThisAndLater, [](EventDraft& d) { move(d, days{5}); });
    const auto months = starts(read({*twentieth.text, twentieth.laterText}));
    TEST_CHECK(months.size() == 4);
    TEST_CHECK(months[3] == at(wall(2027y / April / 20, 16h), kKathmandu));

    // "Every weekday" has no single day to move; only its time can change.
    const auto weekdays = made(meeting(2027y / January / 4, 9h, kKathmandu, "FREQ=WEEKLY;BYDAY=MO,TU,WE,TH,FR"));
    const auto day = starts(weekdays)[3];
    const auto tomorrow = [](EventDraft& d) { move(d, days{1}); };
    TEST_CHECK(change(weekdays, day, EditScope::All, tomorrow).status == EditStatus::RuleTooRich);
    TEST_CHECK(change(weekdays, day, EditScope::ThisAndLater, tomorrow).status == EditStatus::RuleTooRich);
    TEST_CHECK(change(weekdays, day, EditScope::This, tomorrow).status == EditStatus::Done);
  }

  void testRuleChange() {
    const auto once = made(meeting(2027y / January / 7, 16h, kKathmandu));
    const auto weekly = changeEvent(
        once, kId, std::nullopt, EditScope::All,
        [&] {
          auto draft = *readEvent(once, kId, std::nullopt);
          draft.rule = "FREQ=WEEKLY;COUNT=5";
          return draft;
        }(),
        {}, kNow
    );
    const auto all = starts(*weekly.text);
    TEST_CHECK(all.size() == 5);

    const auto everyOther = change(*weekly.text, all[2], EditScope::ThisAndLater, [](EventDraft& d) {
      d.rule = "FREQ=WEEKLY;INTERVAL=2;COUNT=2";
    });
    TEST_CHECK(starts(read({*everyOther.text, everyOther.laterText})) == (std::vector{all[0], all[1], all[2], all[4]}));

    // It stops repeating on the day that was edited.
    const auto single = change(*weekly.text, all[2], EditScope::All, [](EventDraft& d) { d.rule.clear(); });
    TEST_CHECK(starts(*single.text) == std::vector{all[2]});
    TEST_CHECK(!read({*single.text})[0].occurrence.has_value());

    // A start that the rule does not produce moves to the first day it does.
    const auto aligned = made(meeting(2027y / January / 7, 16h, kKathmandu, "FREQ=WEEKLY;BYDAY=MO;COUNT=2"));
    TEST_CHECK(
        starts(aligned)
        == (std::vector{
            at(wall(2027y / January / 11, 16h), kKathmandu), at(wall(2027y / January / 18, 16h), kKathmandu)
        })
    );
  }

  void testZoneChange() {
    const auto file = made(meeting(2027y / March / 1, 9h, kKathmandu, "FREQ=WEEKLY;COUNT=6"));
    const auto all = starts(file);
    const auto edit =
        change(*removeEvent(file, kId, all[1], EditScope::This, kNow).text, all[2], EditScope::All, [](EventDraft& d) {
          d.timeZone = "Europe/London";
        });
    const auto moved = starts(*edit.text);
    TEST_CHECK(moved.size() == 5);
    TEST_CHECK(moved[1] == at(wall(2027y / March / 15, 9h), "Europe/London"));
    TEST_CHECK(moved[4] == at(wall(2027y / April / 5, 9h), "Europe/London")); // summer time
  }

  // A file as another app writes it: guests, its own properties, two events, the zone under its own name.
  constexpr std::string_view kForeign =
      "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Other//App//EN\r\nX-WR-CALNAME:Team\r\n"
      "BEGIN:VTIMEZONE\r\nTZID:/other.org/2020/Europe/Berlin\r\nBEGIN:STANDARD\r\nDTSTART:19701025T030000\r\n"
      "RRULE:FREQ=YEARLY;BYMONTH=10;BYDAY=-1SU\r\nTZOFFSETFROM:+0200\r\nTZOFFSETTO:+0100\r\nEND:STANDARD\r\n"
      "BEGIN:DAYLIGHT\r\nDTSTART:19700329T020000\r\nRRULE:FREQ=YEARLY;BYMONTH=3;BYDAY=-1SU\r\n"
      "TZOFFSETFROM:+0100\r\nTZOFFSETTO:+0200\r\nEND:DAYLIGHT\r\nEND:VTIMEZONE\r\n"
      "BEGIN:VEVENT\r\nUID:event-1\r\nDTSTAMP:20260101T000000Z\r\nSEQUENCE:4\r\nSUMMARY:Sync\r\nLOCATION:\r\n"
      "DTSTART;TZID=/other.org/2020/Europe/Berlin:20270304T100000\r\nDURATION:PT45M\r\n"
      "RRULE:FREQ=WEEKLY;COUNT=5\r\nEXDATE:20270311T090000Z\r\n"
      "ORGANIZER;CN=Maya:mailto:maya@example.com\r\nATTENDEE;PARTSTAT=ACCEPTED:mailto:sam@example.com\r\n"
      "X-OTHER-THING;X-P=1:keep me\r\nDESCRIPTION:Plain\r\nX-ALT-DESC;FMTTYPE=text/html:<b>Plain</b>\r\n"
      "BEGIN:VALARM\r\nACTION:EMAIL\r\nATTENDEE:mailto:sam@example.com\r\nSUMMARY:s\r\nDESCRIPTION:d\r\n"
      "TRIGGER:-PT1H\r\nEND:VALARM\r\nEND:VEVENT\r\n"
      "BEGIN:VEVENT\r\nUID:event-2\r\nDTSTAMP:20260101T000000Z\r\nSUMMARY:Other\r\nDTSTART:20270305T100000Z\r\n"
      "DTEND:20270305T110000Z\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";

  void testForeignFile() {
    const std::string file{kForeign};
    const auto before = read({file});
    TEST_CHECK(before.size() == 5);
    const TimePoint third = at(wall(2027y / March / 18, 10h), "Europe/Berlin");
    const auto shown = readEvent(file, kId, third);
    TEST_CHECK(shown.has_value());
    TEST_CHECK(shown->timeZone == "Europe/Berlin");
    TEST_CHECK(shown->start == wall(2027y / March / 18, 10h));
    TEST_CHECK(shown->end - shown->start == 45min);
    TEST_CHECK(!shown->reminderLeadSeconds.has_value());

    TEST_CHECK(*changeEvent(file, kId, third, EditScope::All, *shown, {}, kNow).text == file);

    for (const EditScope scope : {EditScope::This, EditScope::ThisAndLater, EditScope::All}) {
      const auto edit = change(file, third, scope, [](EventDraft& d) {
        d.title = "Sync 2";
        d.notes = "New";
        d.reminderLeadSeconds = {300};
        move(d, 1h);
      });
      TEST_CHECK(edit.status == EditStatus::Done);
      const std::string& changed = edit.laterText.empty() ? *edit.text : edit.laterText;
      for (const char* kept :
           {"ORGANIZER;CN=Maya:mailto:maya@example.com", "PARTSTAT=ACCEPTED", "X-OTHER-THING;X-P=1:keep me",
            "ACTION:EMAIL", "TRIGGER:-PT5M", "TZID=/other.org/2020/Europe/Berlin"}) {
        if (!changed.contains(kept)) {
          std::println(stderr, "lost {}:\n{}", kept, changed);
        }
        TEST_CHECK(changed.contains(kept));
      }
      TEST_CHECK(edit.text->contains("UID:event-2"));
      TEST_CHECK(edit.text->contains("X-WR-CALNAME:Team"));
      TEST_CHECK(!edit.laterText.contains("event-2"));
      TEST_CHECK(!edit.laterText.contains("UID:event-1"));
      if (scope == EditScope::All) {
        TEST_CHECK(!changed.contains("X-ALT-DESC"));
        TEST_CHECK(changed.contains("SEQUENCE:5"));
      }
      auto events = read(
          {*edit.text, edit.laterText.empty() ? std::string{"BEGIN:VCALENDAR\r\nEND:VCALENDAR\r\n"} : edit.laterText}
      );
      TEST_CHECK(events.size() == 5);
      const auto renamed = std::ranges::count(events, "Sync 2", &CalendarEvent::title);
      TEST_CHECK(renamed == (scope == EditScope::This ? 1 : scope == EditScope::ThisAndLater ? 3 : 4));
    }
    const auto gone = removeEvent(file, kId, third, EditScope::All, kNow);
    TEST_CHECK(gone.text.has_value());
    TEST_CHECK(read({*gone.text}).size() == 1);

    // A line that libical cannot keep: the file is left alone.
    std::string odd = file;
    odd.replace(odd.find("X-OTHER-THING"), 13, "STRANGE THING");
    TEST_CHECK(
        changeEvent(
            odd, kId, third, EditScope::All, EventDraft{.title = "x", .start = shown->start, .end = shown->end}, {},
            kNow
        )
            .status
        == EditStatus::Unreadable
    );
    TEST_CHECK(removeEvent("not a calendar", kId, third, EditScope::All, kNow).status == EditStatus::Unreadable);
    TEST_CHECK(removeEvent(file, "event-9", third, EditScope::All, kNow).status == EditStatus::NotFound);
    TEST_CHECK(removeEvent(file, kId, third + 1h, EditScope::This, kNow).status == EditStatus::NotFound);
    TEST_CHECK(!readEvent(file, "event-9", third).has_value());
  }

  void testLastOneRemoved() {
    std::string file = made(meeting(2027y / January / 7, 16h, kKathmandu, "FREQ=WEEKLY;COUNT=3"));
    const auto all = starts(file);
    file = *removeEvent(file, kId, all[0], EditScope::This, kNow).text;
    file = *removeEvent(file, kId, all[2], EditScope::This, kNow).text;
    TEST_CHECK(starts(file) == std::vector{all[1]});
    TEST_CHECK(!removeEvent(file, kId, all[1], EditScope::This, kNow).text.has_value());
    TEST_CHECK(!removeEvent(file, kId, all[0], EditScope::ThisAndLater, kNow).text.has_value());
  }

} // namespace

TEST_MAIN(event_edit) {
  testNewEvent();
  testAllDay();
  testEverySeries();
  testOtherDay();
  testRuleChange();
  testZoneChange();
  testForeignFile();
  testLastOneRemoved();
  return 0;
}
