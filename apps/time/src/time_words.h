#pragma once

#include "time_rules.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

struct TimeEvent;

// What the pages say about times, in the user's language.
namespace time_words {

  [[nodiscard]] std::string tr(std::string_view key);

  // "14:20" there.
  [[nodiscard]] std::string clock(const std::string& zone, std::int64_t at);
  // "17:45 to 18:45" there.
  [[nodiscard]] std::string range(const std::string& zone, time_rules::Span span);
  // "45 min", "1 h", "1 h 30 min".
  [[nodiscard]] std::string length(std::int64_t seconds);
  // "Thursday 24 December".
  [[nodiscard]] std::string dayTitle(std::chrono::local_days day);
  // "Monday".
  [[nodiscard]] std::string weekdayOf(std::int64_t at);
  // "Today", "Tomorrow", "Tue", "29 Dec".
  [[nodiscard]] std::string shortDay(std::chrono::local_days day, std::chrono::local_days today);
  // "Thu 24 Dec", with the year when it is not this one.
  [[nodiscard]] std::string dayAndDate(std::chrono::local_days day);
  // "December 2026".
  [[nodiscard]] std::string monthAndYear(std::chrono::year_month month);
  [[nodiscard]] std::string monthTitle(std::chrono::year_month month);
  // When an alarm rings: "Every day", "Sunday to Friday", "Every Saturday", "Mon, Wed, Fri"; bit 0 is Sunday, none is
  // once.
  [[nodiscard]] std::string daysText(std::uint8_t days, int firstWeekday);
  // "Maya", else the city's name.
  [[nodiscard]] std::string whoOf(const time_rules::City& city);

  // What an hour means for everyone: the card under the ruler.
  struct Story {
    std::string title;
    std::string note;
    bool works = false; // everyone is awake
  };
  // `cities`: the user first. `events`: the user's, that day.
  [[nodiscard]] Story hourStory(
      std::span<const time_rules::City> cities, time_rules::Span day, time_rules::Span hour,
      std::span<const TimeEvent> events
  );

} // namespace time_words
