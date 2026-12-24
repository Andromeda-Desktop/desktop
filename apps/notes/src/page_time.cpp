#include "page_time.h"

#include "time/time_format.h"

#include <algorithm>
#include <format>

namespace notes::when {

  namespace {

    char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

    bool endsWith(std::string_view text, std::string_view word) {
      return !word.empty() && text.size() >= word.size()
          && std::ranges::equal(text.substr(text.size() - word.size()), word, {}, lower, lower);
    }

    std::string_view trimmed(std::string_view text) {
      while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
        text.remove_prefix(1);
      }
      while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) {
        text.remove_suffix(1);
      }
      return text;
    }

    std::optional<int> number(std::string_view digits) {
      int value = 0;
      for (const char c : digits) {
        if (c < '0' || c > '9') {
          return std::nullopt;
        }
        value = value * 10 + (c - '0');
      }
      return digits.empty() ? std::nullopt : std::optional(value);
    }

  } // namespace

  Clock clockOf(bool hour24) {
    // Locales that write 24 hours have no words for the halves of a day.
    const auto word = [](int hour, const char* otherwise) {
      std::tm tm{};
      tm.tm_hour = hour;
      std::string out = formatStrftime("%p", tm);
      return out.empty() ? std::string(otherwise) : out;
    };
    return {.hour24 = hour24, .am = word(0, "AM"), .pm = word(12, "PM")};
  }

  Date dateAt(std::time_t now) {
    std::tm local{};
    localtime_r(&now, &local);
    return Date(
        std::chrono::year(local.tm_year + 1900), std::chrono::month(static_cast<unsigned>(local.tm_mon + 1)),
        std::chrono::day(static_cast<unsigned>(local.tm_mday))
    );
  }

  bool ahead(const desk::notes::When& when, std::time_t now) {
    if (!when.time) {
      return false;
    }
    std::tm local{};
    localtime_r(&now, &local);
    const Date date = dateAt(now);
    return when.date != date ? when.date > date
                             : *when.time > std::chrono::hours(local.tm_hour) + std::chrono::minutes(local.tm_min);
  }

  std::optional<std::chrono::minutes> timeFrom(std::string_view text, const Clock& clock) {
    text = trimmed(text);
    std::optional<bool> afternoon;
    for (const auto& [word, pm] :
         {std::pair<std::string_view, bool>{clock.am, false}, {clock.pm, true}, {"a.m.", false}, {"p.m.", true},
          {"am", false}, {"pm", true}}) {
      if (endsWith(text, word)) {
        afternoon = pm;
        text = trimmed(text.substr(0, text.size() - word.size()));
        break;
      }
    }
    std::string_view hours = text;
    std::string_view minutes;
    if (const std::size_t colon = text.find(':'); colon != std::string_view::npos) {
      hours = text.substr(0, colon);
      minutes = text.substr(colon + 1);
      if (minutes.size() != 2) {
        return std::nullopt;
      }
    } else if (text.size() > 2) {
      hours = text.substr(0, text.size() - 2);
      minutes = text.substr(text.size() - 2);
    }
    if (hours.size() > 2) {
      return std::nullopt;
    }
    std::optional<int> hour = number(hours);
    const std::optional<int> minute = minutes.empty() ? std::optional(0) : number(minutes);
    if (!hour || !minute || *minute > 59) {
      return std::nullopt;
    }
    if (afternoon) {
      if (*hour < 1 || *hour > 12) {
        return std::nullopt;
      }
      *hour = *hour % 12 + (*afternoon ? 12 : 0);
    }
    if (*hour > 23) {
      return std::nullopt;
    }
    return std::chrono::hours(*hour) + std::chrono::minutes(*minute);
  }

  std::string timeText(std::chrono::minutes time, const Clock& clock) {
    const auto hour = time.count() / 60;
    const auto minute = time.count() % 60;
    if (clock.hour24) {
      return std::format("{:02}:{:02}", hour, minute);
    }
    return std::format("{}:{:02} {}", (hour + 11) % 12 + 1, minute, hour < 12 ? clock.am : clock.pm);
  }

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
