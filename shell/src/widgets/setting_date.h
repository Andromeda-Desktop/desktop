#pragma once

#include <charconv>
#include <chrono>
#include <format>
#include <optional>
#include <string>
#include <string_view>

// How a setting holds a day: "2027-03-14".
namespace settings {

  [[nodiscard]] inline std::optional<std::chrono::year_month_day> parseSettingDate(std::string_view text) {
    if (text.size() != 10 || text[4] != '-' || text[7] != '-') {
      return std::nullopt;
    }
    const auto number = [text](std::size_t at, std::size_t size) {
      unsigned value = 0;
      const char* end = text.data() + at + size;
      const auto [stop, error] = std::from_chars(text.data() + at, end, value);
      return error == std::errc{} && stop == end ? std::optional{value} : std::nullopt;
    };
    const auto year = number(0, 4);
    const auto month = number(5, 2);
    const auto day = number(8, 2);
    if (!year.has_value() || !month.has_value() || !day.has_value()) {
      return std::nullopt;
    }
    const std::chrono::year_month_day date{
        std::chrono::year{static_cast<int>(*year)}, std::chrono::month{*month}, std::chrono::day{*day}
    };
    return date.ok() ? std::optional{date} : std::nullopt;
  }

  [[nodiscard]] inline std::string settingDateText(std::chrono::year_month_day date) {
    return std::format(
        "{:04}-{:02}-{:02}", static_cast<int>(date.year()), static_cast<unsigned>(date.month()),
        static_cast<unsigned>(date.day())
    );
  }

} // namespace settings
