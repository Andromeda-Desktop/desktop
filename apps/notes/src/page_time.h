#pragma once

#include "notes/note.h"

#include <chrono>
#include <ctime>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Calendar dates and clock times of a line's `@` mark: they carry no time zone, so no clock change moves one.
namespace notes::when {

  using Date = std::chrono::year_month_day;

  // How clock times read: 24 hours, or 12 with these words after them.
  struct Clock {
    bool hour24 = true;
    std::string am;
    std::string pm;
  };

  // The locale's words for the halves of a day, "AM" and "PM" where it has none.
  [[nodiscard]] Clock clockOf(bool hour24);

  // The local date at `now`.
  [[nodiscard]] Date dateAt(std::time_t now);

  // Whether `when` has a time that is later than the local one at `now`.
  [[nodiscard]] bool ahead(const desk::notes::When& when, std::time_t now);

  // `16`, `930`, `1630`, `16:30`, `4 pm` (also `am`, `a.m.` and the clock's words); nullopt for anything else.
  [[nodiscard]] std::optional<std::chrono::minutes> timeFrom(std::string_view text, const Clock& clock);

  [[nodiscard]] std::string timeText(std::chrono::minutes time, const Clock& clock);

  // A time as the text shows it: the clock time alone today, else the weekday within the coming six days or the day
  // and month, with the clock time after it. `today` is its word for a date alone.
  [[nodiscard]] std::string
  words(const desk::notes::When& when, const Date& now, const Clock& clock, std::string_view today);

  [[nodiscard]] Date plusDays(const Date& date, int days);

  // The same day of another month, or that month's last.
  [[nodiscard]] Date plusMonths(const Date& date, int months);

  // The first Monday after `today`, or the one after it when that is tomorrow.
  [[nodiscard]] Date nextMonday(const Date& today);

  // The whole weeks that hold `month`, each from `firstWeekday` (0 is Sunday).
  [[nodiscard]] std::vector<Date> monthDays(std::chrono::year_month month, unsigned firstWeekday);

} // namespace notes::when
