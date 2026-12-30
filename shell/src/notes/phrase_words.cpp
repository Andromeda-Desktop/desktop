#include "notes/phrase_words.h"

#include "i18n/i18n.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace {

  std::vector<std::string> alternatives(std::string_view key) {
    const std::string all = i18n::tr(key);
    std::vector<std::string> out;
    for (std::size_t at = 0; at < all.size();) {
      const std::size_t end = std::min(all.find('|', at), all.size());
      if (end > at) {
        out.push_back(all.substr(at, end - at));
      }
      at = end + 1;
    }
    return out;
  }

} // namespace

desk::notes::PhraseWords phraseWords() {
  desk::notes::PhraseWords words{
      .today = alternatives("quick-capture.words.today"),
      .tomorrow = alternatives("quick-capture.words.tomorrow"),
      .at = alternatives("quick-capture.words.at"),
      .on = alternatives("quick-capture.words.on"),
      .in = alternatives("quick-capture.words.in"),
      .minutes = alternatives("quick-capture.words.minutes"),
      .hours = alternatives("quick-capture.words.hours"),
      .days = alternatives("quick-capture.words.days"),
      .weeks = alternatives("quick-capture.words.weeks"),
      .weekdays = {},
      .shortWeekdays = {},
      .months = {},
      .shortMonths = {},
  };
  desk::notes::localeNames(words);
  return words;
}
