#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// What stands at the edges of every page: its number, the name of the file, a date and words of one's own. The helper
// draws them and gives them back as they were asked for.
namespace viewer {

  // How page numbers are written: "3", "3 / 12", "Page 3", "३", "३ / १२", "पृष्ठ ३".
  inline constexpr std::size_t kNumberPatterns = 6;
  // And dates: "26 December 2026", "2026-12-26", "११ पुस २०८३", "२०८३/०९/११".
  inline constexpr std::size_t kDatePatterns = 4;
  inline constexpr std::size_t kPlaces = 6;

  enum class LineKind : std::uint8_t { Number, Name, Date, Words };

  struct PageLine {
    LineKind kind = LineKind::Number;
    std::uint32_t place = 4; // 0 to 2 at the top, 3 to 5 at the bottom
    std::size_t how = 0;     // the pattern of a number or a date
    std::string text;        // what stands before the number, the date, or the words; of a name nothing
    bool operator==(const PageLine&) const = default;
  };

  struct PageNumbers {
    std::vector<PageLine> lines{PageLine{}};
    float size = 10.0F;
    int first = 1;
    unsigned least = 1;  // digits
    bool sheets = false; // printed on both sides: left and right change places on every second page
    bool operator==(const PageNumbers&) const = default;
  };

  // `page` is the word for a page in all of these.
  [[nodiscard]] std::string numberExample(std::size_t pattern, long n, long all, std::string_view page);
  [[nodiscard]] bool numberIsNepali(std::size_t pattern);
  [[nodiscard]] std::string dateText(std::size_t pattern, std::chrono::year_month_day day);
  [[nodiscard]] std::chrono::year_month_day today();

  // What this line says on page `n` of up to `all`.
  [[nodiscard]] std::string said(const PageLine& line, const PageNumbers& of, long n, long all, std::string_view name, std::string_view page);
  // The number's line, or null.
  [[nodiscard]] PageLine* numberOf(PageNumbers& numbers);

  // The first number as it is typed, with what stands before it: "1", "0001", "AB-000120".
  [[nodiscard]] std::string startText(const PageNumbers& numbers);
  void setStart(PageNumbers& numbers, std::string_view typed);

  // What PagesNumber takes, without the pages, and what StampsReply gives. Lines that say nothing are left out.
  [[nodiscard]] std::vector<std::uint8_t> bytesOf(const PageNumbers& numbers, std::string_view name, std::string_view page);
  [[nodiscard]] PageNumbers numbersFrom(std::span<const std::uint8_t> bytes, std::string_view page);

} // namespace viewer
