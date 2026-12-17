#pragma once

#include "calendar/bikram_sambat.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <ctime>
#include <optional>
#include <string>

namespace island_date {

  inline std::string localText(const char* format, const std::tm& local) {
    std::array<char, 64> buffer{};
    return {buffer.data(), std::strftime(buffer.data(), buffer.size(), format, &local)};
  }

  inline std::optional<bikram_sambat::Date> nepaliToday(bool nepali, const std::tm& local) {
    if (!nepali) {
      return std::nullopt;
    }
    using namespace std::chrono;
    return bikram_sambat::fromGregorian(sys_days{
        year{local.tm_year + 1900} / month{static_cast<unsigned>(local.tm_mon + 1)}
        / day{static_cast<unsigned>(local.tm_mday)}
    });
  }

  struct LaneDate {
    std::string weekday;
    std::string day;
  };

  // The date changes at midnight, including the weekday and the B.S. month
  // boundary. Format both labels from the caller's single local sample.
  inline LaneDate laneDate(bool nepali, const std::tm& local) {
    auto weekday = localText("%a", local);
    std::ranges::transform(weekday, weekday.begin(),
                           [](char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c; });
    const auto bs = nepaliToday(nepali, local);
    return {.weekday = weekday, .day = bs ? std::to_string(bs->day) : localText("%-d", local)};
  }

} // namespace island_date
