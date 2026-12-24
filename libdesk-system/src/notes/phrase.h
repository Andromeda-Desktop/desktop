#pragma once

#include "notes/note.h"

#include <array>
#include <chrono>
#include <cstddef>
#include <ctime>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The one reader of times a person typed. Calendar dates and clock times carry no time zone, as a line's `@` mark
// does, so no clock change moves one.
namespace desk::notes {

  // How clock times read: 24 hours, or 12 with these words after them.
  struct Clock {
    bool hour24 = true;
    std::string am;
    std::string pm;
  };

  // The clock of the locale's words for the halves of a day.
  [[nodiscard]] Clock clockOf(bool hour24);

  // The local date at `now`.
  [[nodiscard]] std::chrono::year_month_day dateAt(std::time_t now);

  // Whether `when` has a time that is later than the local one at `now`.
  [[nodiscard]] bool ahead(const When& when, std::time_t now);

  // `16`, `930`, `1630`, `16:30`, `4 pm` (also `am`, `a.m.` and the clock's words); nullopt for anything else.
  [[nodiscard]] std::optional<std::chrono::minutes> timeFrom(std::string_view text, const Clock& clock);

  [[nodiscard]] std::string timeText(std::chrono::minutes time, const Clock& clock);

  // The words a phrase is made of. Several words for one meaning are each their own entry.
  struct PhraseWords {
    std::vector<std::string> today;
    std::vector<std::string> tomorrow;
    std::vector<std::string> at;
    std::vector<std::string> on;
    std::vector<std::string> in;
    std::vector<std::string> minutes;
    std::vector<std::string> hours;
    std::vector<std::string> days;
    std::vector<std::string> weeks;
    std::array<std::string, 7> weekdays; // from Sunday
    std::array<std::string, 7> shortWeekdays;
    std::array<std::string, 12> months;
    std::array<std::string, 12> shortMonths;
  };

  // Fills the day and month names from the locale.
  void localeNames(PhraseWords& words);

  struct Phrase {
    Range range; // in the text
    When when;
  };

  // The last time phrase of `text` as typed at `now`; words inside a range of `plain` are only words. A phrase does
  // not cross a line.
  [[nodiscard]] std::optional<Phrase> lastPhrase(
      std::string_view text, const PhraseWords& words, const Clock& clock, std::time_t now,
      std::span<const Range> plain = {}
  );

  // Where `range` of `before` is in `after`; nullopt when the change between them touched it.
  [[nodiscard]] std::optional<Range> movedRange(Range range, std::string_view before, std::string_view after);

} // namespace desk::notes
