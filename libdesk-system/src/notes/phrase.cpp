#include "notes/phrase.h"

#include "time/time_format.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cctype>
#include <format>
#include <utility>

namespace desk::notes {

  namespace {

    using Date = std::chrono::year_month_day;
    using std::chrono::minutes;

    char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

    bool endsWith(std::string_view text, std::string_view word) {
      return !word.empty() && text.size() >= word.size()
          && std::ranges::equal(text.substr(text.size() - word.size()), word, {}, lower, lower);
    }

    std::string_view trimmed(std::string_view text) {
      while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
        text.remove_prefix(1);
      }
      while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) {
        text.remove_suffix(1);
      }
      return text;
    }

    std::optional<int> number(std::string_view digits) {
      int value = 0;
      for (const char c : digits) {
        if (c < '0' || c > '9') {
          return std::nullopt;
        }
        value = value * 10 + (c - '0');
      }
      return digits.empty() ? std::nullopt : std::optional(value);
    }

    std::tm localAt(std::time_t at) {
      std::tm local{};
      localtime_r(&at, &local);
      return local;
    }

    Date dateOf(const std::tm& local) {
      return Date(
          std::chrono::year(local.tm_year + 1900), std::chrono::month(static_cast<unsigned>(local.tm_mon + 1)),
          std::chrono::day(static_cast<unsigned>(local.tm_mday))
      );
    }

    // A word of the text, without the punctuation around it.
    struct Token {
      std::size_t begin = 0;
      std::size_t end = 0;
      std::string_view core;
      std::string_view tail; // the punctuation after it
      std::string folded;
      std::size_t line = 0;
      bool opens = false; // punctuation before it
    };

    struct Time {
      minutes at;
      std::size_t next = 0;
    };

    struct Day {
      When when;
      bool needsTime = false; // a short day name alone is an ordinary word
      bool whole = false;     // says its own time
      std::size_t next = 0;
    };

    PhraseWords folded(PhraseWords words) {
      const auto fold = [](auto& list) {
        for (std::string& word : list) {
          word = StringUtils::foldForSearch(word);
        }
      };
      fold(words.today);
      fold(words.tomorrow);
      fold(words.at);
      fold(words.on);
      fold(words.in);
      fold(words.minutes);
      fold(words.hours);
      fold(words.days);
      fold(words.weeks);
      fold(words.weekdays);
      fold(words.shortWeekdays);
      fold(words.months);
      fold(words.shortMonths);
      return words;
    }

    class Reader {
    public:
      Reader(
          std::string_view text, const PhraseWords& words, const Clock& clock, std::time_t now,
          std::span<const Range> plain
      )
          : m_words(folded(words)), m_clock(clock), m_now(now), m_local(localAt(now)), m_today(dateOf(m_local)),
            m_halves{"am", "pm", "a.m.", "p.m.", StringUtils::foldForSearch(clock.am),
                     StringUtils::foldForSearch(clock.pm)} {
        split(text);
        for (Token& token : m_tokens) {
          const bool hidden = std::ranges::any_of(plain, [&](const Range& range) {
            return range.begin < token.end && token.begin < range.end;
          });
          if (hidden) {
            token.core = {};
            token.folded.clear();
          }
        }
      }

      [[nodiscard]] std::optional<Phrase> last() const {
        std::optional<Phrase> found;
        for (std::size_t i = 0; i < m_tokens.size();) {
          if (const auto one = phraseAt(i)) {
            found = Phrase{{m_tokens[i].begin, m_tokens[one->next - 1].end}, one->when};
            i = one->next;
          } else {
            ++i;
          }
        }
        return found;
      }

    private:
      void split(std::string_view text) {
        constexpr std::string_view kBefore = "([{\"'";
        constexpr std::string_view kAfter = ".,;:!?)]}\"'";
        std::size_t line = 0;
        for (std::size_t at = 0; at < text.size();) {
          if (text[at] == ' ' || text[at] == '\t' || text[at] == '\r' || text[at] == '\n') {
            line += text[at] == '\n' ? 1U : 0U;
            ++at;
            continue;
          }
          const std::size_t stop = std::min(text.find_first_of(" \t\r\n", at), text.size());
          std::size_t begin = at;
          std::size_t end = stop;
          while (begin < end && kBefore.contains(text[begin])) {
            ++begin;
          }
          while (end > begin && kAfter.contains(text[end - 1])) {
            --end;
          }
          // `p.m.` keeps its last point.
          if (end < stop && text[end] == '.' && isHalf(StringUtils::foldForSearch(text.substr(begin, end + 1 - begin)))) {
            ++end;
          }
          Token token;
          token.begin = begin;
          token.end = end;
          token.core = text.substr(begin, end - begin);
          token.tail = text.substr(end, stop - end);
          token.folded = StringUtils::foldForSearch(token.core);
          token.line = line;
          token.opens = begin != at;
          m_tokens.push_back(std::move(token));
          at = stop;
        }
      }

      [[nodiscard]] bool isHalf(std::string_view folded) const {
        return !folded.empty() && std::ranges::contains(m_halves, folded);
      }

      // Whether the word after `i` continues what `i` is part of, over nothing but `between`.
      [[nodiscard]] bool joins(std::size_t i, std::string_view between = {}) const {
        return i + 1 < m_tokens.size() && m_tokens[i].line == m_tokens[i + 1].line && !m_tokens[i + 1].opens
            && (m_tokens[i].tail.empty() || (m_tokens[i].tail.size() == 1 && between.contains(m_tokens[i].tail[0])));
      }

      [[nodiscard]] bool is(std::size_t i, const std::vector<std::string>& words) const {
        return std::ranges::contains(words, m_tokens[i].folded);
      }

      template <std::size_t N>
      [[nodiscard]] std::optional<unsigned> named(std::size_t i, const std::array<std::string, N>& names) const {
        for (std::size_t at = 0; at < N; ++at) {
          if (!names[at].empty() && names[at] == m_tokens[i].folded) {
            return static_cast<unsigned>(at);
          }
        }
        return std::nullopt;
      }

      [[nodiscard]] std::optional<unsigned> monthAt(std::size_t i) const {
        auto month = named(i, m_words.months);
        if (!month) {
          month = named(i, m_words.shortMonths);
        }
        return month ? std::optional(*month + 1) : std::nullopt;
      }

      [[nodiscard]] std::optional<int> digitsAt(std::size_t i, std::size_t most) const {
        return m_tokens[i].core.size() <= most ? number(m_tokens[i].core) : std::nullopt;
      }

      // `at 4`, a time only beside a day that is sure to be one: 1 to 6 are the afternoon, and today takes the half of
      // the day that is still ahead. Before a name or a number it is part of an address or a count.
      [[nodiscard]] std::optional<Time> bareHourAt(std::size_t i, const Date& date) const {
        if (!is(i, m_words.at) || !joins(i)) {
          return std::nullopt;
        }
        const std::string_view digits = m_tokens[i + 1].core;
        const std::optional<int> hour = digitsAt(i + 1, 2);
        if (!hour || *hour > 23) {
          return std::nullopt;
        }
        if (joins(i + 1) && !m_tokens[i + 2].core.empty()) {
          const char next = m_tokens[i + 2].core.front();
          if ((next >= 'A' && next <= 'Z') || (next >= '0' && next <= '9')) {
            return std::nullopt;
          }
        }
        minutes at = std::chrono::hours(*hour);
        if (*hour >= 1 && *hour < 12 && digits.front() != '0') {
          const minutes later = at + std::chrono::hours(12);
          const minutes now = std::chrono::hours(m_local.tm_hour) + minutes(m_local.tm_min);
          if (*hour <= 6 || (date == m_today && at <= now && later > now)) {
            at = later;
          }
        }
        return Time{at, i + 2};
      }

      // Otherwise a clock time needs a colon or a half of the day: a number alone is never a time.
      [[nodiscard]] std::optional<Time> timeAt(std::size_t i) const {
        if (is(i, m_words.at)) {
          if (!joins(i)) {
            return std::nullopt;
          }
          ++i;
        }
        const std::string_view core = m_tokens[i].core;
        if (joins(i) && isHalf(m_tokens[i + 1].folded)) {
          const std::string two = std::string(core) + " " + std::string(m_tokens[i + 1].core);
          if (const auto at = timeFrom(two, m_clock)) {
            return Time{*at, i + 2};
          }
        }
        if (core.find_first_not_of("0123456789") == std::string_view::npos) {
          return std::nullopt;
        }
        const auto at = timeFrom(core, m_clock);
        return at ? std::optional(Time{*at, i + 1}) : std::nullopt;
      }

      [[nodiscard]] Day on(const Date& date, std::size_t next, bool needsTime = false) const {
        return {.when = {date, std::nullopt}, .needsTime = needsTime, .whole = false, .next = next};
      }

      [[nodiscard]] Date after(int days) const {
        return Date(std::chrono::sys_days(m_today) + std::chrono::days(days));
      }

      // The next day of that name, never today.
      [[nodiscard]] Date weekday(unsigned wanted) const {
        return after(static_cast<int>((wanted + 6U - static_cast<unsigned>(m_local.tm_wday)) % 7U) + 1);
      }

      // `3 jan` and `jan 3`, with a year after them or the next time the day comes.
      [[nodiscard]] std::optional<Day> calendarAt(std::size_t i) const {
        if (!joins(i, ".")) {
          return std::nullopt;
        }
        std::optional<unsigned> month = monthAt(i + 1);
        std::optional<int> day = month && joins(i) ? digitsAt(i, 2) : std::nullopt;
        if (!day) {
          month = monthAt(i);
          day = month ? digitsAt(i + 1, 2) : std::nullopt;
        }
        if (!day || *day < 1) {
          return std::nullopt;
        }
        const std::chrono::month_day wanted{std::chrono::month(*month), std::chrono::day(static_cast<unsigned>(*day))};
        if (!wanted.ok()) {
          return std::nullopt;
        }
        if (joins(i + 1, ".,") && m_tokens[i + 2].core.size() == 4) {
          if (const auto year = number(m_tokens[i + 2].core); year && *year >= 1900) {
            const Date date{std::chrono::year(*year), wanted.month(), wanted.day()};
            return date.ok() ? std::optional(on(date, i + 3)) : std::nullopt;
          }
        }
        // 29 February may be years away.
        for (std::chrono::year year = m_today.year(); year <= m_today.year() + std::chrono::years(8); ++year) {
          const Date date{year, wanted.month(), wanted.day()};
          if (date.ok() && date >= m_today) {
            return on(date, i + 2);
          }
        }
        return std::nullopt;
      }

      // `in 20 minutes`, `in 3 days`.
      [[nodiscard]] std::optional<Day> fromNowAt(std::size_t i) const {
        if (!is(i, m_words.in) || !joins(i) || !joins(i + 1)) {
          return std::nullopt;
        }
        const std::optional<int> count = digitsAt(i + 1, 4);
        if (!count) {
          return std::nullopt;
        }
        const std::size_t unit = i + 2;
        if (is(unit, m_words.days)) {
          return on(after(*count), i + 3);
        }
        if (is(unit, m_words.weeks)) {
          return on(after(*count * 7), i + 3);
        }
        const int seconds = is(unit, m_words.minutes) ? 60 : is(unit, m_words.hours) ? 3600 : 0;
        if (seconds == 0) {
          return std::nullopt;
        }
        // The next whole minute, so that it is never early.
        const std::time_t due = (m_now + static_cast<std::time_t>(*count) * seconds + 59) / 60 * 60;
        const std::tm local = localAt(due);
        return Day{
            .when = {dateOf(local), std::chrono::hours(local.tm_hour) + minutes(local.tm_min)},
            .needsTime = false,
            .whole = true,
            .next = i + 3,
        };
      }

      [[nodiscard]] std::optional<Day> dayAt(std::size_t i) const {
        if (const auto relative = fromNowAt(i)) {
          return relative;
        }
        if (is(i, m_words.on)) {
          if (!joins(i)) {
            return std::nullopt;
          }
          ++i;
        }
        if (is(i, m_words.today)) {
          return on(m_today, i + 1);
        }
        if (is(i, m_words.tomorrow)) {
          return on(after(1), i + 1);
        }
        if (const auto day = named(i, m_words.weekdays)) {
          return on(weekday(*day), i + 1);
        }
        if (const auto day = named(i, m_words.shortWeekdays)) {
          return on(weekday(*day), i + 1, true);
        }
        return calendarAt(i);
      }

      // A day with the time after it, or a time with the day after it.
      [[nodiscard]] std::optional<Day> phraseAt(std::size_t i) const {
        if (const auto day = dayAt(i)) {
          if (day->whole) {
            return day;
          }
          // `3 Jan. at 8:00`: the point of a shortened month ends nothing.
          const bool shortened = named(day->next - 1, m_words.shortMonths).has_value();
          if (day->next < m_tokens.size() && joins(day->next - 1, shortened ? ".," : ",")) {
            auto time = timeAt(day->next);
            if (!time && !day->needsTime) {
              time = bareHourAt(day->next, day->when.date);
            }
            if (time) {
              return Day{.when = {day->when.date, time->at}, .needsTime = false, .whole = true, .next = time->next};
            }
          }
          if (!day->needsTime) {
            return day;
          }
        }
        const auto time = timeAt(i);
        if (!time) {
          // `at 4 tomorrow`
          if (is(i, m_words.at) && joins(i) && joins(i + 1)) {
            if (const auto day = dayAt(i + 2); day && !day->whole && !day->needsTime) {
              if (const auto hour = bareHourAt(i, day->when.date)) {
                return Day{.when = {day->when.date, hour->at}, .needsTime = false, .whole = true, .next = day->next};
              }
            }
          }
          return std::nullopt;
        }
        if (time->next < m_tokens.size() && joins(time->next - 1, ",")) {
          if (const auto day = dayAt(time->next); day && !day->whole) {
            return Day{.when = {day->when.date, time->at}, .needsTime = false, .whole = true, .next = day->next};
          }
        }
        const minutes now = std::chrono::hours(m_local.tm_hour) + minutes(m_local.tm_min);
        return Day{
            .when = {time->at > now ? m_today : after(1), time->at},
            .needsTime = false,
            .whole = true,
            .next = time->next,
        };
      }

      PhraseWords m_words; // folded once: a read compares them with every word
      const Clock& m_clock;
      std::time_t m_now;
      std::tm m_local;
      Date m_today;
      std::array<std::string, 6> m_halves;
      std::vector<Token> m_tokens;
    };

  } // namespace

  Clock clockOf(bool hour24) {
    // Locales that write 24 hours have no words for the halves of a day.
    const auto word = [](int hour, const char* otherwise) {
      std::tm tm{};
      tm.tm_hour = hour;
      std::string out = formatStrftime("%p", tm);
      return out.empty() ? std::string(otherwise) : out;
    };
    return {.hour24 = hour24, .am = word(0, "AM"), .pm = word(12, "PM")};
  }

  std::chrono::year_month_day dateAt(std::time_t now) { return dateOf(localAt(now)); }

  bool ahead(const When& when, std::time_t now) {
    if (!when.time) {
      return false;
    }
    const std::tm local = localAt(now);
    const Date date = dateOf(local);
    return when.date != date ? when.date > date
                             : *when.time > std::chrono::hours(local.tm_hour) + minutes(local.tm_min);
  }

  std::optional<std::chrono::minutes> timeFrom(std::string_view text, const Clock& clock) {
    text = trimmed(text);
    std::optional<bool> afternoon;
    for (const auto& [word, pm] :
         {std::pair<std::string_view, bool>{clock.am, false}, {clock.pm, true}, {"a.m.", false}, {"p.m.", true},
          {"am", false}, {"pm", true}}) {
      if (endsWith(text, word)) {
        afternoon = pm;
        text = trimmed(text.substr(0, text.size() - word.size()));
        break;
      }
    }
    std::string_view hours = text;
    std::string_view rest;
    if (const std::size_t colon = text.find(':'); colon != std::string_view::npos) {
      hours = text.substr(0, colon);
      rest = text.substr(colon + 1);
      if (rest.size() != 2) {
        return std::nullopt;
      }
    } else if (text.size() > 2) {
      hours = text.substr(0, text.size() - 2);
      rest = text.substr(text.size() - 2);
    }
    if (hours.size() > 2) {
      return std::nullopt;
    }
    std::optional<int> hour = number(hours);
    const std::optional<int> minute = rest.empty() ? std::optional(0) : number(rest);
    if (!hour || !minute || *minute > 59) {
      return std::nullopt;
    }
    if (afternoon) {
      if (*hour < 1 || *hour > 12) {
        return std::nullopt;
      }
      *hour = *hour % 12 + (*afternoon ? 12 : 0);
    }
    if (*hour > 23) {
      return std::nullopt;
    }
    return std::chrono::hours(*hour) + minutes(*minute);
  }

  std::string timeText(std::chrono::minutes time, const Clock& clock) {
    const auto hour = time.count() / 60;
    const auto minute = time.count() % 60;
    if (clock.hour24) {
      return std::format("{:02}:{:02}", hour, minute);
    }
    return std::format("{}:{:02} {}", (hour + 11) % 12 + 1, minute, hour < 12 ? clock.am : clock.pm);
  }

  void localeNames(PhraseWords& words) {
    const auto name = [](const char* format, const std::tm& tm) {
      std::string out = formatStrftime(format, tm);
      while (!out.empty() && out.back() == '.') {
        out.pop_back();
      }
      return out;
    };
    for (std::size_t i = 0; i < words.weekdays.size(); ++i) {
      std::tm tm{};
      tm.tm_wday = static_cast<int>(i);
      words.weekdays[i] = name("%A", tm);
      words.shortWeekdays[i] = name("%a", tm);
    }
    for (std::size_t i = 0; i < words.months.size(); ++i) {
      std::tm tm{};
      tm.tm_mon = static_cast<int>(i);
      tm.tm_mday = 1;
      words.months[i] = name("%B", tm);
      words.shortMonths[i] = name("%b", tm);
    }
  }

  std::optional<Phrase> lastPhrase(
      std::string_view text, const PhraseWords& words, const Clock& clock, std::time_t now,
      std::span<const Range> plain
  ) {
    return Reader(text, words, clock, now, plain).last();
  }

  std::optional<Range> movedRange(Range range, std::string_view before, std::string_view after) {
    const std::size_t shortest = std::min(before.size(), after.size());
    std::size_t prefix = 0;
    while (prefix < shortest && before[prefix] == after[prefix]) {
      ++prefix;
    }
    std::size_t suffix = 0;
    while (suffix < shortest - prefix && before[before.size() - 1 - suffix] == after[after.size() - 1 - suffix]) {
      ++suffix;
    }
    if (range.end > prefix) {
      if (range.begin < before.size() - suffix) {
        return std::nullopt;
      }
      range.begin = range.begin + after.size() - before.size();
      range.end = range.end + after.size() - before.size();
    }
    // A letter or digit written against it makes it part of another word.
    const auto joined = [&after](std::size_t at) {
      const auto c = static_cast<unsigned char>(after[at]);
      return c >= 0x80 || std::isalnum(c) != 0;
    };
    if ((range.begin > 0 && joined(range.begin - 1)) || (range.end < after.size() && joined(range.end))) {
      return std::nullopt;
    }
    return range;
  }

} // namespace desk::notes
