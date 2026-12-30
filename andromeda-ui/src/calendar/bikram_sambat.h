#pragma once

#include <chrono>
#include <optional>
#include <string>
#include <string_view>

// Bikram Sambat (B.S.), the official calendar of Nepal. Its month lengths follow the sidereal solar year and are set
// each year by the Nepal Panchanga Nirnayak Samiti, so they come from a table, not a formula.
namespace bikram_sambat {

  // The table covers 2000-01-01 B.S. (1943-04-14) through the last day of 2090 B.S. (2034-04-13).
  inline constexpr int kFirstYear = 2000;
  inline constexpr int kLastYear = 2090;

  struct Date {
    int year = 0;
    int month = 0; // 0 = Baisakh ... 11 = Chaitra
    int day = 0;   // 1-based

    bool operator==(const Date&) const = default;
  };

  // Days in a B.S. month; 0 outside the table.
  [[nodiscard]] int daysInMonth(int year, int month) noexcept;
  [[nodiscard]] bool supported(int year, int month) noexcept;

  [[nodiscard]] std::optional<Date> fromGregorian(std::chrono::sys_days day) noexcept;
  [[nodiscard]] std::optional<std::chrono::sys_days> toGregorian(Date date) noexcept;

  // A running month number, so the months between two dates are a subtraction.
  [[nodiscard]] constexpr int monthIndex(int year, int month) noexcept { return year * 12 + month; }

  // Latin transliteration, as printed on Nepali calendars in English: Baisakh, Jestha, ... Chaitra.
  [[nodiscard]] std::string_view monthName(int month) noexcept;
  // As written in Nepali: वैशाख, जेठ, ... चैत.
  [[nodiscard]] std::string_view nepaliMonthName(int month) noexcept;
  // The number in Devanagari digits.
  [[nodiscard]] std::string nepaliNumber(int value);

} // namespace bikram_sambat
