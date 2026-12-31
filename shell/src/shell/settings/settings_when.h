#pragma once

#include <ctime>
#include <string>

// How the lists of what happened name a time.
namespace settings::when {

  // "Today", "Yesterday", the weekday, or "3 December" from a week ago on.
  [[nodiscard]] std::string day(std::time_t time, std::time_t now);
  // "14:08".
  [[nodiscard]] std::string clock(std::time_t time);

} // namespace settings::when
