#include "page_time.h"

#include "time/time_format.h"

#include <algorithm>

namespace notes::when {

  std::string words(const desk::notes::When& when, const Date& now, const Clock& clock, std::string_view today) {
    const auto days = (std::chrono::sys_days(when.date) - std::chrono::sys_days(now)).count();
    const std::string time = when.time ? timeText(*when.time, clock) : std::string();
    if (days == 0) {
      return when.time ? time : std::string(today);
    }
    std::tm tm{};
    tm.tm_year = static_cast<int>(when.date.year()) - 1900;
    tm.tm_mon = static_cast<int>(static_cast<unsigned>(when.date.month())) - 1;
    tm.tm_mday = static_cast<int>(static_cast<unsigned>(when.date.day()));
    tm.tm_wday = static_cast<int>(std::chrono::weekday(std::chrono::sys_days(when.date)).c_encoding());
    const std::string day = formatStrftime(days > 0 && days < 7 ? "%a" : "%-d %b", tm);
    return when.time ? day + " " + time : day;
  }

  Date plusDays(const Date& date, int days) { return Date(std::chrono::sys_days(date) + std::chrono::days(days)); }

  Date plusMonths(const Date& date, int months) {
    const std::chrono::year_month month = date.year() / date.month() + std::chrono::months(months);
    const auto last = static_cast<unsigned>((month / std::chrono::last).day());
    return month / std::chrono::day(std::min(static_cast<unsigned>(date.day()), last));
  }

  Date nextMonday(const Date& today) {
    const std::chrono::weekday weekday{std::chrono::sys_days(today)};
    int days = static_cast<int>((std::chrono::Monday - weekday).count());
    if (days < 2) {
      days += 7;
    }
    return plusDays(today, days);
  }

  std::vector<Date> monthDays(std::chrono::year_month month, unsigned firstWeekday) {
    const std::chrono::sys_days first{month / std::chrono::day(1)};
    const std::chrono::sys_days last{month / std::chrono::last};
    const auto lead = (std::chrono::weekday(first).c_encoding() + 7 - firstWeekday) % 7;
    std::vector<Date> out;
    for (auto day = first - std::chrono::days(lead); day <= last || out.size() % 7 != 0; day += std::chrono::days(1)) {
      out.emplace_back(day);
    }
    return out;
  }

} // namespace notes::when
