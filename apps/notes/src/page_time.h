#pragma once

#include "notes/phrase.h"

#include <chrono>
#include <string>
#include <string_view>
#include <vector>

// What the time panel of the page adds to the clock and the reader of `notes/phrase.h`.
namespace notes::when {

  using Date = std::chrono::year_month_day;

  using desk::notes::ahead;
  using desk::notes::Clock;
  using desk::notes::clockOf;
  using desk::notes::dateAt;
  using desk::notes::timeFrom;
  using desk::notes::timeText;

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
