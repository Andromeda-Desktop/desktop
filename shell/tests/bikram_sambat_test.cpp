#include "calendar/bikram_sambat.h"
#include "shell/island/island_date.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <chrono>

namespace {

  using namespace std::chrono;
  using bikram_sambat::Date;

  sys_days ad(int y, unsigned m, unsigned d) { return sys_days{year{y} / month{m} / day{d}}; }

  void checkPair(Date bs, sys_days gregorian) {
    TEST_CHECK(bikram_sambat::toGregorian(bs) == gregorian);
    TEST_CHECK(bikram_sambat::fromGregorian(gregorian) == bs);
  }

} // namespace

TEST_MAIN(bikram_sambat) {
  // Opposite sides of a local midnight that is also a B.S. month boundary.
  const std::tm before{.tm_sec = 59, .tm_min = 59, .tm_hour = 23, .tm_mday = 15,
                       .tm_mon = 11, .tm_year = 126, .tm_wday = 2};
  const std::tm after{.tm_mday = 16, .tm_mon = 11, .tm_year = 126, .tm_wday = 3};
  const auto last = island_date::laneDate(true, before);
  const auto next = island_date::laneDate(true, after);
  const auto gregorian = island_date::laneDate(false, after);
  TEST_CHECK(last.weekday == "TUE" && last.day == "29");
  TEST_CHECK(next.weekday == "WED" && next.day == "1");
  TEST_CHECK(gregorian.weekday == "WED" && gregorian.day == "16");

  // The table's first day, and published dates: each B.S. New Year (1 Baisakh), Constitution Day (3 Asoj 2072) and
  // 1 Poush 2083.
  checkPair({.year = 2000, .month = 0, .day = 1}, ad(1943, 4, 14));
  checkPair({.year = 2072, .month = 5, .day = 3}, ad(2015, 9, 20));
  checkPair({.year = 2079, .month = 0, .day = 1}, ad(2022, 4, 14));
  checkPair({.year = 2080, .month = 0, .day = 1}, ad(2023, 4, 14));
  checkPair({.year = 2081, .month = 0, .day = 1}, ad(2024, 4, 13));
  checkPair({.year = 2082, .month = 0, .day = 1}, ad(2025, 4, 14));
  checkPair({.year = 2083, .month = 0, .day = 1}, ad(2026, 4, 14));
  checkPair({.year = 2083, .month = 8, .day = 1}, ad(2026, 12, 16));
  checkPair({.year = 2090, .month = 11, .day = 30}, ad(2034, 4, 13));

  // Outside the table there is no answer, and an impossible day is refused.
  TEST_CHECK(!bikram_sambat::fromGregorian(ad(1943, 4, 13)).has_value());
  TEST_CHECK(!bikram_sambat::fromGregorian(ad(2034, 4, 14)).has_value());
  TEST_CHECK(!bikram_sambat::toGregorian({.year = 1999, .month = 11, .day = 30}).has_value());
  TEST_CHECK(!bikram_sambat::toGregorian({.year = 2091, .month = 0, .day = 1}).has_value());
  TEST_CHECK(!bikram_sambat::toGregorian({.year = 2083, .month = 8, .day = 31}).has_value());
  TEST_CHECK(!bikram_sambat::toGregorian({.year = 2083, .month = 12, .day = 1}).has_value());
  TEST_CHECK(bikram_sambat::daysInMonth(2083, 8) == 30);
  TEST_CHECK(bikram_sambat::daysInMonth(2091, 0) == 0);

  // Every day of the table converts there and back, one day after the other.
  sys_days expected = ad(1943, 4, 14);
  for (int y = bikram_sambat::kFirstYear; y <= bikram_sambat::kLastYear; ++y) {
    for (int m = 0; m < 12; ++m) {
      const int length = bikram_sambat::daysInMonth(y, m);
      TEST_CHECK(length >= 29 && length <= 32);
      for (int d = 1; d <= length; ++d) {
        const Date date{.year = y, .month = m, .day = d};
        TEST_CHECK(bikram_sambat::toGregorian(date) == expected);
        TEST_CHECK(bikram_sambat::fromGregorian(expected) == date);
        expected += days{1};
      }
    }
  }

  TEST_CHECK(bikram_sambat::monthName(0) == "Baisakh");
  TEST_CHECK(bikram_sambat::monthName(8) == "Poush");
  TEST_CHECK(bikram_sambat::monthName(11) == "Chaitra");
  TEST_CHECK(bikram_sambat::monthName(12).empty());
  TEST_CHECK(bikram_sambat::nepaliMonthName(8) == "पुस" && bikram_sambat::nepaliMonthName(-1).empty());
  TEST_CHECK(bikram_sambat::nepaliNumber(2083) == "२०८३" && bikram_sambat::nepaliNumber(-5) == "-५");
  return 0;
}
