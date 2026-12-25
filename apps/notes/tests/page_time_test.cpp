// The dates and clock times of the time panel.
#include "page_time.h"

#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <random>

namespace {

  using namespace notes::when;
  using std::chrono::day;
  using std::chrono::month;
  using std::chrono::sys_days;
  using std::chrono::year;

  std::string g_case = "start";

  void check(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL %s (%s)\n", what, g_case.c_str());
      std::exit(1);
    }
  }

  Date date(int y, unsigned m, unsigned d) { return year(y) / month(m) / day(d); }

  void typed() {
    const Clock clock{.hour24 = false, .am = "vorm.", .pm = "nachm."};
    const auto at = [](int hour, int minute = 0) {
      return std::optional(std::chrono::minutes(hour * 60 + minute));
    };
    for (const auto& [text, expected] : {
             std::pair{"16", at(16)}, {"0", at(0)}, {"7", at(7)}, {"07", at(7)}, {"930", at(9, 30)}, {"1630", at(16, 30)},
             {"0005", at(0, 5)}, {"16:30", at(16, 30)}, {"6:05", at(6, 5)}, {" 23:59 ", at(23, 59)}, {"4 pm", at(16)},
             {"4pm", at(16)}, {"4 PM", at(16)}, {"4 p.m.", at(16)}, {"4:15 am", at(4, 15)}, {"12 am", at(0)},
             {"12 pm", at(12)}, {"12:30 pm", at(12, 30)}, {"430 pm", at(16, 30)}, {"4 nachm.", at(16)},
             {"4 vorm.", at(4)},
         }) {
      g_case = text;
      check(timeFrom(text, clock) == expected, "an accepted time");
    }
    for (const char* text : {
             "", " ", "24", "2400", "16:60", "1660", "16:5", "16:", ":30", "1:2:3", "12345", "13 pm", "0 am", "pm",
             "4 xm", "4h", "16.30", "-4", "+4", "four", "4 p", "16:30:00", "１６",
         }) {
      g_case = text;
      check(!timeFrom(text, clock), "a refused time");
    }
  }

  void written() {
    const Clock day24{.hour24 = true, .am = "AM", .pm = "PM"};
    const Clock day12{.hour24 = false, .am = "AM", .pm = "PM"};
    check(timeText(std::chrono::minutes(0), day24) == "00:00" && timeText(std::chrono::minutes(16 * 60), day24) == "16:00",
          "24 hours");
    check(timeText(std::chrono::minutes(0), day12) == "12:00 AM" && timeText(std::chrono::minutes(12 * 60 + 5), day12) == "12:05 PM"
              && timeText(std::chrono::minutes(16 * 60), day12) == "4:00 PM",
          "12 hours");
    for (int minute = 0; minute < 24 * 60; ++minute) {
      g_case = std::to_string(minute);
      for (const Clock& clock : {day24, day12}) {
        check(timeFrom(timeText(std::chrono::minutes(minute), clock), clock) == std::chrono::minutes(minute),
              "what is written is read back");
      }
    }
    g_case = "words";
    const Date now = date(2026, 12, 30);
    const std::optional<std::chrono::minutes> at = std::chrono::minutes(16 * 60);
    check(words({now, at}, now, day24, "Today") == "16:00" && words({now, {}}, now, day24, "Today") == "Today", "today");
    check(words({date(2027, 1, 1), at}, now, day24, "Today") == "Fri 16:00", "a day of the coming week, across the year");
    check(words({date(2027, 1, 5), {}}, now, day12, "Today") == "Tue", "six days ahead");
    check(words({date(2027, 1, 6), at}, now, day12, "Today") == "6 Jan 4:00 PM", "further ahead");
    check(words({date(2026, 12, 29), {}}, now, day24, "Today") == "29 Dec", "a day gone by");
  }

  void dates() {
    g_case = "month ends";
    check(plusDays(date(2026, 12, 31), 1) == date(2027, 1, 1) && plusDays(date(2027, 1, 1), -1) == date(2026, 12, 31),
          "across the year");
    check(plusDays(date(2028, 2, 28), 1) == date(2028, 2, 29) && plusDays(date(2027, 2, 28), 1) == date(2027, 3, 1),
          "29 February");
    check(plusMonths(date(2027, 1, 31), 1) == date(2027, 2, 28) && plusMonths(date(2028, 1, 31), 1) == date(2028, 2, 29)
              && plusMonths(date(2026, 12, 15), 1) == date(2027, 1, 15) && plusMonths(date(2027, 3, 31), -1) == date(2027, 2, 28)
              && plusMonths(date(2028, 2, 29), 12) == date(2029, 2, 28),
          "a month on keeps the day, or takes the last");

    g_case = "next Monday";
    check(nextMonday(date(2026, 12, 24)) == date(2026, 12, 28), "Thursday");
    check(nextMonday(date(2026, 12, 27)) == date(2027, 1, 4), "Sunday: tomorrow is Monday, so the one after");
    check(nextMonday(date(2026, 12, 28)) == date(2027, 1, 4), "Monday");
    std::mt19937 random(20261224);
    for (int i = 0; i < 20000; ++i) {
      const Date today = plusDays(date(2020, 1, 1), static_cast<int>(random() % 7000));
      g_case = std::to_string(i);
      const Date next = nextMonday(today);
      const auto ahead = (sys_days(next) - sys_days(today)).count();
      check(std::chrono::weekday(sys_days(next)) == std::chrono::Monday && ahead >= 2 && ahead <= 8, "a Monday past tomorrow");

      const auto shown = today.year() / today.month();
      const unsigned first = static_cast<unsigned>(random() % 7);
      const std::vector<Date> grid = monthDays(shown, first);
      check(grid.size() % 7 == 0 && grid.size() >= 28 && grid.size() <= 42, "whole weeks");
      check(std::chrono::weekday(sys_days(grid.front())).c_encoding() == first, "the week starts where asked");
      for (std::size_t at = 1; at < grid.size(); ++at) {
        check(sys_days(grid[at]) - sys_days(grid[at - 1]) == std::chrono::days(1), "days in a row");
      }
      check(sys_days(grid.front()) <= sys_days(shown / day(1)) && sys_days(grid.back()) >= sys_days(shown / std::chrono::last)
                && sys_days(grid[7]) > sys_days(shown / day(1)) && sys_days(grid[grid.size() - 8]) < sys_days(shown / std::chrono::last),
            "the month, and no spare week");
    }
  }

  // Berlin turns its clocks at 01:00 UTC on 29 March and 25 October 2026; the date still changes at local midnight.
  void clockChanges() {
    setenv("TZ", "Europe/Berlin", 1);
    tzset();
    const auto utc = [](int y, int m, int d, int h, int min) {
      std::tm tm{};
      tm.tm_year = y - 1900;
      tm.tm_mon = m - 1;
      tm.tm_mday = d;
      tm.tm_hour = h;
      tm.tm_min = min;
      return timegm(&tm);
    };
    g_case = "clock changes";
    check(dateAt(utc(2026, 3, 28, 22, 59)) == date(2026, 3, 28) && dateAt(utc(2026, 3, 28, 23, 0)) == date(2026, 3, 29),
          "midnight before the clocks go forward");
    check(dateAt(utc(2026, 3, 29, 21, 59)) == date(2026, 3, 29) && dateAt(utc(2026, 3, 29, 22, 0)) == date(2026, 3, 30),
          "midnight after");
    check(dateAt(utc(2026, 10, 25, 22, 59)) == date(2026, 10, 25) && dateAt(utc(2026, 10, 25, 23, 0)) == date(2026, 10, 26),
          "midnight after they go back");
    check(plusDays(date(2026, 3, 28), 1) == date(2026, 3, 29) && plusDays(date(2026, 3, 29), 1) == date(2026, 3, 30),
          "a day is a day over the change");
  }

} // namespace

int main() {
  std::setlocale(LC_ALL, "C");
  typed();
  written();
  dates();
  clockChanges();
  std::puts("page_time: ok");
}
