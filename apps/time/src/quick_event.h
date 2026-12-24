#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <string_view>

// An event written as one line in English: "Lunch with Priya Friday 1pm", "Rent
// 1 Jan every month".
struct QuickEvent {
  std::string title;
  std::chrono::local_seconds start;
  std::chrono::local_seconds end; // of an all-day event: the day after its last one
  bool allDay = false;
  std::string rule; // an iCalendar RRULE; empty: once

  bool operator==(const QuickEvent&) const = default;
};

// Reads the day, the time, the length and the repeat out of `line`; what is
// left is the title. `now` is the clock on the wall. A line without a day or a
// time has no event in it: `event` is empty, and `title` keeps the words.
struct QuickRead {
  std::string title;
  std::optional<QuickEvent> event;
};
[[nodiscard]] QuickRead readQuickEvent(std::string_view line, std::chrono::local_seconds now);

// "13:00", "1pm" and "9" as minutes after midnight; nullopt when it is no time.
[[nodiscard]] std::optional<int> readClock(std::string_view text);
