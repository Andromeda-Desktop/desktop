#include "quick_event.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <format>
#include <vector>

namespace {

  using namespace std::chrono;

  struct Word {
    std::string text;  // as typed
    std::string lower; // small letters, without the comma or full stop at its end
    bool used = false;
  };

  std::string lowered(std::string_view text) {
    std::string out(text);
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    while (!out.empty() && (out.back() == ',' || out.back() == '.' || out.back() == ';')) {
      out.pop_back();
    }
    return out;
  }

  std::vector<Word> wordsOf(std::string_view line) {
    std::vector<Word> words;
    std::size_t at = 0;
    while (at < line.size()) {
      const std::size_t from = line.find_first_not_of(" \t\n", at);
      if (from == std::string_view::npos) {
        break;
      }
      const std::size_t to = std::min(line.find_first_of(" \t\n", from), line.size());
      words.push_back(
          {.text = std::string(line.substr(from, to - from)), .lower = lowered(line.substr(from, to - from))}
      );
      at = to;
    }
    return words;
  }

  // All of `text` as a number of at most `digits` digits.
  std::optional<int> number(std::string_view text, std::size_t digits = 4) {
    int value = 0;
    if (text.empty() || text.size() > digits || !std::ranges::all_of(text, [](unsigned char c) {
          return std::isdigit(c) != 0;
        })) {
      return std::nullopt;
    }
    std::from_chars(text.data(), text.data() + text.size(), value);
    return value;
  }

  std::optional<unsigned> weekdayOf(std::string_view word) {
    constexpr std::array<std::string_view, 7> kNames{"sunday",   "monday", "tuesday", "wednesday",
                                                     "thursday", "friday", "saturday"};
    for (unsigned i = 0; i < kNames.size(); ++i) {
      if (word == kNames[i]
          || word == kNames[i].substr(0, 3)
          || (i == 2 && word == "tues")
          || (i == 4 && (word == "thur" || word == "thurs"))) {
        return i;
      }
    }
    return std::nullopt;
  }

  std::optional<unsigned> monthOf(std::string_view word) {
    constexpr std::array<std::string_view, 12> kNames{"january",   "february", "march",    "april",
                                                      "may",       "june",     "july",     "august",
                                                      "september", "october",  "november", "december"};
    for (unsigned i = 0; i < kNames.size(); ++i) {
      if (word == kNames[i] || word == kNames[i].substr(0, 3) || (i == 8 && word == "sept")) {
        return i + 1;
      }
    }
    return std::nullopt;
  }

  // "3", "3rd", "21st".
  std::optional<unsigned> dayOfMonth(std::string_view word) {
    for (const std::string_view end : {"st", "nd", "rd", "th"}) {
      if (word.ends_with(end)) {
        word.remove_suffix(2);
        break;
      }
    }
    const auto day = number(word, 2);
    return day.has_value() && *day >= 1 && *day <= 31 ? std::optional<unsigned>(static_cast<unsigned>(*day))
                                                      : std::nullopt;
  }

  // A time of day as it was written; `exact` when nothing about it is a guess.
  struct Clock {
    int minutes = 0;
    bool exact = false;
  };

  // "1pm", "1:30pm", "13:00", "noon", and with `bare` also "5".
  std::optional<Clock> clockOf(std::string_view word, bool bare) {
    if (word == "noon") {
      return Clock{.minutes = 12 * 60, .exact = true};
    }
    if (word == "midnight") {
      return Clock{.minutes = 0, .exact = true};
    }
    std::optional<bool> afternoon;
    for (const auto& [end, pm] :
         {std::pair<std::string_view, bool>{"am", false}, {"pm", true}, {"a.m", false}, {"p.m", true}}) {
      if (word.ends_with(end)) {
        afternoon = pm;
        word.remove_suffix(end.size());
        break;
      }
    }
    const std::size_t colon = word.find_first_of(":.");
    const auto hour = number(word.substr(0, colon), 2);
    const auto minute = colon == std::string_view::npos ? std::optional<int>(0) : number(word.substr(colon + 1), 2);
    if (!hour.has_value()
        || !minute.has_value()
        || *minute > 59
        || (colon != std::string_view::npos && word.size() - colon != 3)) {
      return std::nullopt;
    }
    if (afternoon.has_value()) {
      if (*hour < 1 || *hour > 12) {
        return std::nullopt;
      }
      return Clock{.minutes = (*hour % 12 + (*afternoon ? 12 : 0)) * 60 + *minute, .exact = true};
    }
    if (*hour > 23 || (colon == std::string_view::npos && !bare)) {
      return std::nullopt;
    }
    // "13:00" and "09:00" are the 24-hour clock; "5" and "5:30" are not said for
    // before breakfast.
    const bool exact = *hour == 0 || *hour > 12 || (colon == 2 && word.front() == '0');
    return Clock{.minutes = (*hour + (!exact && *hour < 7 ? 12 : 0)) * 60 + *minute, .exact = exact};
  }

  bool joins(std::string_view word) {
    constexpr std::array<std::string_view, 9> kJoins{"at", "on", "from", "by", "this", "the", "@", "-", "in"};
    return std::ranges::find(kJoins, word) != kJoins.end();
  }

  class Reader {
  public:
    Reader(std::string_view line, local_seconds now) : m_words(wordsOf(line)), m_now(now), m_today(floor<days>(now)) {}

    QuickRead read() {
      for (std::size_t i = 0; i < m_words.size(); ++i) {
        if (!m_words[i].used) {
          (void)(repeat(i) || length(i) || time(i) || date(i));
        }
      }
      QuickRead out{.title = title(), .event = std::nullopt};
      if (!m_day.has_value() && !m_from.has_value() && m_rule.empty()) {
        return out;
      }
      QuickEvent event;
      event.title = out.title;
      event.rule = m_rule;
      if (!m_from.has_value()) {
        const local_days day = m_day.value_or(m_today);
        event.allDay = true;
        event.start = day;
        event.end = day + days{1};
      } else {
        if (m_night && !m_fromExact && *m_from < 12 * 60) {
          *m_from += 12 * 60;
        }
        local_days day = m_day.value_or(m_today);
        // A time that is over today means the next day that it can be.
        if ((!m_day.has_value() || m_seriesStep > 0) && day + minutes{*m_from} <= m_now) {
          day += days{std::max(m_seriesStep, 1)};
        }
        event.start = day + minutes{*m_from};
        event.end = event.start + minutes{m_length.value_or(60)};
        if (m_to.has_value()) {
          event.end = day + minutes{*m_to};
          if (event.end <= event.start) {
            event.end += days{1};
          }
        }
      }
      out.event = std::move(event);
      return out;
    }

  private:
    [[nodiscard]] std::string_view at(std::size_t i) const {
      return i < m_words.size() && !m_words[i].used ? std::string_view(m_words[i].lower) : std::string_view();
    }

    // Takes `count` words from `i` on, and the small word before them that joined
    // them to the title.
    void take(std::size_t i, std::size_t count) {
      for (std::size_t k = i; k < i + count; ++k) {
        m_words[k].used = true;
      }
      while (i > 0 && !m_words[i - 1].used && joins(m_words[i - 1].lower)) {
        m_words[--i].used = true;
      }
    }

    [[nodiscard]] local_days next(unsigned weekday, bool today) const {
      const auto ahead = (std::chrono::weekday{weekday} - std::chrono::weekday{m_today}).count();
      return m_today + days{ahead == 0 && !today ? 7 : ahead};
    }

    bool repeat(std::size_t i) {
      const std::string_view word = at(i);
      if (word == "daily" || word == "weekly" || word == "monthly" || word == "yearly") {
        m_rule = word == "daily" ? "FREQ=DAILY"
            : word == "weekly"   ? "FREQ=WEEKLY"
            : word == "monthly"  ? "FREQ=MONTHLY"
                                 : "FREQ=YEARLY";
        take(i, 1);
        return true;
      }
      if (word != "every" && word != "each") {
        return false;
      }
      const std::string_view what = at(i + 1);
      constexpr std::array<const char*, 7> kDays{"SU", "MO", "TU", "WE", "TH", "FR", "SA"};
      if (what == "day") {
        m_rule = "FREQ=DAILY";
      } else if (what == "week") {
        m_rule = "FREQ=WEEKLY";
      } else if (what == "month") {
        m_rule = "FREQ=MONTHLY";
      } else if (what == "year") {
        m_rule = "FREQ=YEARLY";
      } else if (what == "weekday" || what == "workday") {
        m_rule = "FREQ=WEEKLY;BYDAY=MO,TU,WE,TH,FR";
        const unsigned today = std::chrono::weekday{m_today}.c_encoding();
        m_day = m_today + days{today == 6 ? 2 : today == 0 ? 1 : 0};
        m_seriesStep = today == 5 ? 3 : 1;
      } else if (const auto day = weekdayOf(what.ends_with("days") ? what.substr(0, what.size() - 1) : what)) {
        m_rule = std::format("FREQ=WEEKLY;BYDAY={}", kDays[*day]);
        m_day = next(*day, true);
        m_seriesStep = 7;
      } else {
        return false;
      }
      take(i, 2);
      return true;
    }

    // "for 2 hours", "for 30 min", "for 1.5h"
    bool length(std::size_t i) {
      if (at(i) != "for") {
        return false;
      }
      std::string_view amount = at(i + 1);
      std::string_view unit = at(i + 2);
      std::size_t count = 3;
      const std::size_t digits = amount.find_first_not_of("0123456789.");
      if (digits != std::string_view::npos && digits > 0) {
        unit = amount.substr(digits);
        amount = amount.substr(0, digits);
        count = 2;
      } else if (amount == "an" || amount == "a" || amount == "one") {
        amount = "1";
      }
      double value = 0.0;
      const auto [end, error] = std::from_chars(amount.data(), amount.data() + amount.size(), value);
      if (error != std::errc{} || end != amount.data() + amount.size() || value <= 0.0) {
        return false;
      }
      const bool hours = unit == "h" || unit == "hr" || unit == "hrs" || unit == "hour" || unit == "hours";
      const bool mins = unit == "m" || unit == "min" || unit == "mins" || unit == "minute" || unit == "minutes";
      if ((!hours && !mins) || value * (hours ? 60.0 : 1.0) > 24.0 * 60.0) {
        return false;
      }
      m_length = std::max(1, static_cast<int>(value * (hours ? 60.0 : 1.0)));
      take(i, count);
      return true;
    }

    bool time(std::size_t i) {
      if (m_from.has_value() || at(i).empty()) {
        return false;
      }
      const bool said =
          i > 0 && (m_words[i - 1].lower == "at" || m_words[i - 1].lower == "@" || m_words[i - 1].lower == "from");
      std::string_view word = at(i);
      std::size_t count = 1;
      std::optional<Clock> from;
      std::optional<Clock> to;
      // "1-3pm", "13:00-14:00"
      const std::size_t dash = word.find('-');
      if (dash != std::string_view::npos && dash > 0) {
        from = clockOf(word.substr(0, dash), true);
        to = clockOf(word.substr(dash + 1), true);
        if (!from.has_value() || !to.has_value() || (!to->exact && !word.contains(':') && !said)) {
          return false;
        }
      } else {
        // "1 pm"
        std::string joined(word);
        if (at(i + 1) == "am" || at(i + 1) == "pm") {
          joined += at(i + 1);
          count = 2;
        }
        const std::string_view link = at(i + count);
        const bool ranged = link == "to" || link == "until" || link == "till" || link == "-";
        from = clockOf(joined, said || ranged);
        if (!from.has_value()) {
          return false;
        }
        if (ranged) {
          std::string last(at(i + count + 1));
          std::size_t more = 2;
          if (at(i + count + 2) == "am" || at(i + count + 2) == "pm") {
            last += at(i + count + 2);
            more = 3;
          }
          if ((to = clockOf(last, true)).has_value()) {
            count += more;
          }
          // "7 to go": the first number is a time only with the second one.
          if (!to.has_value() && !clockOf(joined, said).has_value()) {
            return false;
          }
        }
      }
      if (to.has_value() && to->exact && !from->exact) {
        // "1 to 3pm" and "11 to 1pm": the start is the last one before the end.
        const int half = 12 * 60;
        from->minutes %= half;
        if (from->minutes + half < to->minutes) {
          from->minutes += half;
        }
      } else if (to.has_value() && !to->exact && to->minutes <= from->minutes && to->minutes + 12 * 60 < 24 * 60) {
        to->minutes += 12 * 60;
      }
      m_from = from->minutes;
      m_fromExact = from->exact || (to.has_value() && to->exact);
      if (to.has_value()) {
        m_to = to->minutes;
      }
      take(i, count);
      return true;
    }

    bool date(std::size_t i) {
      if (m_day.has_value() || at(i).empty()) {
        return false;
      }
      const std::string_view word = at(i);
      if (word == "today" || word == "tonight") {
        m_day = m_today;
        m_night = word == "tonight";
        take(i, 1);
        return true;
      }
      if (word == "tomorrow" || word == "tmrw") {
        m_day = m_today + days{1};
        take(i, 1);
        return true;
      }
      if (word == "next") {
        const std::string_view what = at(i + 1);
        if (const auto day = weekdayOf(what)) {
          // The one in the week after this one, which starts on Monday.
          const local_days monday = m_today - (std::chrono::weekday{m_today} - Monday) + days{7};
          m_day = monday + (std::chrono::weekday{*day} - Monday);
        } else if (what == "week") {
          m_day = m_today + days{7};
        } else if (what == "month") {
          const year_month_day today{m_today};
          m_day = clamped(today.year() / today.month() + months{1}, static_cast<unsigned>(today.day()));
        } else {
          return false;
        }
        take(i, 2);
        return true;
      }
      if (word == "in" && (at(i + 2) == "days" || at(i + 2) == "day" || at(i + 2) == "weeks" || at(i + 2) == "week")) {
        const auto count = number(at(i + 1) == "a" ? "1" : at(i + 1), 3);
        if (!count.has_value()) {
          return false;
        }
        m_day = m_today + days{*count * (at(i + 2).starts_with("week") ? 7 : 1)};
        take(i, 3);
        return true;
      }
      if (const auto day = weekdayOf(word)) {
        // "Sat" and "sun" are words too: a short one needs a big first letter.
        if (word.size() == 3
            && std::isupper(static_cast<unsigned char>(m_words[i].text.front())) == 0
            && (word == "sat" || word == "sun")) {
          return false;
        }
        m_day = next(*day, false);
        take(i, 1);
        return true;
      }
      // 2026-12-25
      if (word.size() == 10 && word[4] == '-' && word[7] == '-') {
        const auto year = number(word.substr(0, 4));
        const auto month = number(word.substr(5, 2));
        const auto day = number(word.substr(8, 2));
        if (year.has_value() && month.has_value() && day.has_value()) {
          return set(std::chrono::year{*year} / *month / *day, i, 1);
        }
        return false;
      }
      // "25 Dec", "Dec 25", either with a year after it
      std::optional<unsigned> month = monthOf(word);
      std::optional<unsigned> day = dayOfMonth(at(i + 1));
      if (!month.has_value() || !day.has_value()) {
        day = dayOfMonth(word);
        month = monthOf(at(i + 1));
      }
      if (!month.has_value() || !day.has_value()) {
        return false;
      }
      if (const auto year = number(at(i + 2)); year.has_value() && *year >= 1900) {
        return set(std::chrono::year{*year} / *month / *day, i, 3);
      }
      const year_month_day today{m_today};
      year_month_day date = today.year() / *month / *day;
      if (!date.ok() || local_days{date} < m_today) {
        date = (today.year() + years{1}) / *month / *day;
      }
      return set(date, i, 2);
    }

    bool set(year_month_day date, std::size_t i, std::size_t count) {
      if (!date.ok()) {
        return false;
      }
      m_day = local_days{date};
      take(i, count);
      return true;
    }

    [[nodiscard]] static local_days clamped(year_month month, unsigned day) {
      const year_month_day date = month / std::chrono::day{day};
      return date.ok() ? local_days{date} : local_days{month / last};
    }

    [[nodiscard]] std::string title() {
      if (m_night && !m_from.has_value()) {
        m_from = 20 * 60;
      }
      std::string out;
      for (const Word& word : m_words) {
        if (!word.used) {
          out += (out.empty() ? "" : " ") + word.text;
        }
      }
      while (!out.empty() && (out.back() == ',' || out.back() == '-')) {
        out.pop_back();
      }
      return out;
    }

    std::vector<Word> m_words;
    local_seconds m_now;
    local_days m_today;
    std::optional<local_days> m_day;
    std::optional<int> m_from; // minutes after midnight
    std::optional<int> m_to;
    std::optional<int> m_length;
    bool m_fromExact = false;
    bool m_night = false;
    int m_seriesStep = 0; // days to the next one of a series whose day was not
                          // written; 0: no such series
    std::string m_rule;
  };

} // namespace

std::optional<int> readClock(std::string_view text) {
  std::string word = lowered(text);
  std::erase_if(word, [](unsigned char c) { return std::isspace(c) != 0; });
  const auto clock = clockOf(word, true);
  if (!clock.has_value()) {
    return std::nullopt;
  }
  // A line guesses that "5:30" is in the afternoon; a form that shows "17:30" takes it as written.
  return !clock->exact && clock->minutes >= 13 * 60 ? clock->minutes - 12 * 60 : clock->minutes;
}

QuickRead readQuickEvent(std::string_view line, local_seconds now) { return Reader(line, now).read(); }
