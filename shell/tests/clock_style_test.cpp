#include "tests/test_check.h"
#include "tests/test_main.h"
#include "shell/auth/clock_style.h"

#include <ctime>
#include <string>
#include <vector>

namespace {

  std::tm at(int h, int m, int s) {
    std::tm t{};
    t.tm_hour = h;
    t.tm_min = m;
    t.tm_sec = s;
    return t;
  }

  using Lines = std::vector<std::string>;

} // namespace

TEST_MAIN(clock_style) {
  const ClockStyle& line = clockStyleById("classic");
  TEST_CHECK((clockLines(line, at(9, 5, 7), {.h24 = true}) == Lines{"09:05"}));
  TEST_CHECK((clockLines(line, at(21, 5, 7), {.h24 = false}) == Lines{"9:05"}));
  TEST_CHECK((clockLines(line, at(0, 30, 0), {.h24 = false}) == Lines{"12:30"}));
  TEST_CHECK((clockLines(line, at(21, 5, 7), {.h24 = true, .seconds = true}) == Lines{"21:05:07"}));

  const ClockStyle& stacked = clockStyleById("stacked");
  TEST_CHECK((clockLines(stacked, at(10, 42, 3), {}) == Lines{"10", "42"}));
  TEST_CHECK((clockLines(stacked, at(10, 42, 3), {.seconds = true}) == Lines{"10", "42", "03"}));

  // A line of digits stacks when asked; words and dials do not.
  TEST_CHECK((clockLines(line, at(9, 5, 7), {.stacked = true}) == Lines{"09", "05"}));
  TEST_CHECK((clockLines(line, at(9, 5, 7), {.seconds = true, .stacked = true}) == Lines{"09", "05", "07"}));
  TEST_CHECK(clockStacks(line) && !clockStacks(stacked) && !clockStacks(clockStyleById("words")));
  TEST_CHECK(!clockStacks(clockStyleById("analog")));

  const ClockStyle& nepali = clockStyleById("devanagari");
  TEST_CHECK(nepali.devanagari && nepali.inkIsDigits());
  TEST_CHECK((clockLines(nepali, at(10, 9, 0), {}) == Lines{"१०:०९"}));
  TEST_CHECK((clockLines(nepali, at(23, 45, 0), {.stacked = true}) == Lines{"२३", "४५"}));

  const ClockStyle& words = clockStyleById("words");
  TEST_CHECK((clockLines(words, at(22, 42, 0), {}) == Lines{"ten", "forty-two"}));
  TEST_CHECK((clockLines(words, at(0, 0, 0), {}) == Lines{"twelve", "o'clock"}));
  TEST_CHECK((clockLines(words, at(7, 5, 0), {}) == Lines{"seven", "oh five"}));
  TEST_CHECK((clockLines(words, at(13, 15, 0), {}) == Lines{"one", "fifteen"}));

  // Cormorant: a light book serif from its own file, with a weight axis of 300 to 700.
  const ClockStyle& cormorant = clockStyleById("cormorant");
  TEST_CHECK(cormorant.id == "cormorant" && cormorant.family == "Cormorant Garamond");
  TEST_CHECK(cormorant.file == "CormorantGaramond-Variable.ttf" && cormorant.layout == ClockLayout::Line);
  TEST_CHECK((clockLines(cormorant, at(14, 45, 0), {.h24 = false}) == Lines{"2:45"}));
  const ClockFontAxes cormorantAxes = clockFontAxes(cormorant);
  TEST_CHECK(cormorantAxes.weightMin == 300.0F && cormorantAxes.weightMax == 700.0F);
  TEST_CHECK(clockWeightFor(cormorant, {.weight = 900}, 0) == 700);

  TEST_CHECK(clockStyleById("no-such-style").id == clockStyles().front().id);
  TEST_CHECK(clockSizeFor("xl") == 120.0F && clockSizeFor("") == 0.0F);
  TEST_CHECK(clockPlaceFor("400,365") == (ClockAt{.x = 400, .y = 365}) && clockPlaceText({.x = 7, .y = 1000}) == "7,1000");
  for (const char* none : {"", "400", "400,", ",5", "1001,5", "-1,5", "4 0,5", "4,5,6", "0.4,0.5"}) {
    TEST_CHECK(!clockPlaceFor(none));
  }
  return 0;
}
