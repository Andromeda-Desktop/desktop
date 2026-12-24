#include "quick_event.h"

#include <chrono>
#include <cstdio>
#include <format>
#include <string>
#include <string_view>

namespace {

  int failures = 0;

  // Thursday 24 December 2026, 14:20.
  constexpr std::chrono::local_seconds kNow =
      std::chrono::local_days{std::chrono::year{2026} / 12 / 24} + std::chrono::hours{14} + std::chrono::minutes{20};

  void expect(std::string_view line, std::string_view want) {
    const QuickRead read = readQuickEvent(line, kNow);
    std::string got = read.title + " |";
    if (read.event.has_value()) {
      const QuickEvent& event = *read.event;
      got += event.allDay ? std::format(" {:%F} to {:%F}", event.start, event.end)
                          : std::format(" {:%F %R} to {:%F %R}", event.start, event.end);
      got += event.rule.empty() ? "" : " " + event.rule;
    }
    if (got != want) {
      std::printf(
          "FAIL: %.*s\n  got  %s\n  want %.*s\n", static_cast<int>(line.size()), line.data(), got.c_str(),
          static_cast<int>(want.size()), want.data()
      );
      ++failures;
    }
  }

} // namespace

int main() {
  // A weekday is the next one, also when today is one.
  expect("Lunch with Priya Friday 1pm", "Lunch with Priya | 2026-12-25 13:00 to 2026-12-25 14:00");
  expect("Lunch with Priya on Thursday at 1", "Lunch with Priya | 2026-12-31 13:00 to 2026-12-31 14:00");
  expect("next monday standup 9:30", "standup | 2026-12-28 09:30 to 2026-12-28 10:30");
  expect("Review next Friday 10am", "Review | 2027-01-01 10:00 to 2027-01-01 11:00");
  // A time alone is today, or tomorrow once it is over.
  expect("Call mom 6pm", "Call mom | 2026-12-24 18:00 to 2026-12-24 19:00");
  expect("Call mom 9am", "Call mom | 2026-12-25 09:00 to 2026-12-25 10:00");
  expect("Dinner tonight", "Dinner | 2026-12-24 20:00 to 2026-12-24 21:00");
  expect("Dinner tonight 7", "Dinner 7 | 2026-12-24 20:00 to 2026-12-24 21:00");
  expect("Dinner tonight at 7:30", "Dinner | 2026-12-24 19:30 to 2026-12-24 20:30");
  // Ranges and lengths.
  expect("Workshop tomorrow 1-3pm", "Workshop | 2026-12-25 13:00 to 2026-12-25 15:00");
  expect("Workshop tomorrow 11 to 1pm", "Workshop | 2026-12-25 11:00 to 2026-12-25 13:00");
  expect("Workshop tomorrow from 11 to 1pm", "Workshop | 2026-12-25 11:00 to 2026-12-25 13:00");
  expect("Party 31 Dec 22:00 to 02:00", "Party | 2026-12-31 22:00 to 2027-01-01 02:00");
  expect("Focus 15:00-16:30", "Focus | 2026-12-24 15:00 to 2026-12-24 16:30");
  expect("Gym tomorrow 7am for 45 min", "Gym | 2026-12-25 07:00 to 2026-12-25 07:45");
  expect("Gym tomorrow 7am for 1.5h", "Gym | 2026-12-25 07:00 to 2026-12-25 08:30");
  // Days.
  expect("Rent 1 Jan every month", "Rent | 2027-01-01 to 2027-01-02 FREQ=MONTHLY");
  expect("Dentist Jan 5th 2027 14:30", "Dentist | 2027-01-05 14:30 to 2027-01-05 15:30");
  expect("Trip 2027-02-28", "Trip | 2027-02-28 to 2027-03-01");
  expect("Pay the bill in 3 days", "Pay the bill | 2026-12-27 to 2026-12-28");
  expect(
      "Standup every weekday 9am",
      "Standup | 2026-12-25 09:00 to 2026-12-25 10:00 "
      "FREQ=WEEKLY;BYDAY=MO,TU,WE,TH,FR"
  );
  expect("Yoga every Saturday 8am", "Yoga | 2026-12-26 08:00 to 2026-12-26 09:00 FREQ=WEEKLY;BYDAY=SA");
  // Numbers and words that are part of the title stay in it.
  expect("Buy 3 lamps tomorrow", "Buy 3 lamps | 2026-12-25 to 2026-12-26");
  expect("Lift 7 to go", "Lift 7 to go |");
  expect("Read chapter 12", "Read chapter 12 |");
  expect("Watch the sun rise", "Watch the sun rise |");
  expect("Feb 30 nothing", "Feb 30 nothing |");
  expect("", " |");
  expect("tomorrow", " | 2026-12-25 to 2026-12-26");
  // A field of the form takes the clock as it is written.
  const auto check = [](bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL: %s\n", what);
      ++failures;
    }
  };
  check(readClock("13:00") == 780 && readClock("1pm") == 780 && readClock("1 PM") == 780, "one");
  check(
      readClock("5:30") == 330 && readClock("9") == 540 && readClock("0:15") == 15 && readClock("12:10") == 730,
      "as written"
  );
  check(!readClock("").has_value() && !readClock("25:00").has_value() && !readClock("soon").has_value(), "no time");
  if (failures == 0) {
    std::puts("ok");
  }
  return failures == 0 ? 0 : 1;
}
