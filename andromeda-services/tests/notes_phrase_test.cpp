// The times a person types into quick capture.
#include "notes/phrase.h"
#include "tests/test_main.h"

#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <random>

namespace {

  using namespace desk::notes;
  using std::chrono::day;
  using std::chrono::month;
  using std::chrono::minutes;
  using std::chrono::sys_days;
  using std::chrono::year;
  using Date = std::chrono::year_month_day;

  std::string g_case = "start";

  void check(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "FAIL %s (%s)\n", what, g_case.c_str());
      std::exit(1);
    }
  }

  Date date(int y, unsigned m, unsigned d) { return year(y) / month(m) / day(d); }

  Date plus(const Date& from, int days) { return Date(sys_days(from) + std::chrono::days(days)); }

  std::time_t local(const Date& on, int hour, int minute, int second = 0) {
    std::tm tm{};
    tm.tm_year = static_cast<int>(on.year()) - 1900;
    tm.tm_mon = static_cast<int>(static_cast<unsigned>(on.month())) - 1;
    tm.tm_mday = static_cast<int>(static_cast<unsigned>(on.day()));
    tm.tm_hour = hour;
    tm.tm_min = minute;
    tm.tm_sec = second;
    tm.tm_isdst = -1;
    return mktime(&tm);
  }

  PhraseWords english() {
    PhraseWords words{
        .today = {"today"},
        .tomorrow = {"tomorrow"},
        .at = {"at"},
        .on = {"on"},
        .in = {"in"},
        .minutes = {"minute", "minutes", "min", "mins"},
        .hours = {"hour", "hours"},
        .days = {"day", "days"},
        .weeks = {"week", "weeks"},
        .weekdays = {},
        .shortWeekdays = {},
        .months = {},
        .shortMonths = {},
    };
    localeNames(words);
    return words;
  }

  const Clock k24{.hour24 = true, .am = "AM", .pm = "PM"};
  const Clock k12{.hour24 = false, .am = "AM", .pm = "PM"};

  struct Read {
    std::string said;
    std::optional<When> when;
  };

  Read read(std::string_view text, std::time_t now, const Clock& clock = k24) {
    static const PhraseWords words = english();
    const auto found = lastPhrase(text, words, clock, now);
    if (!found) {
      return {};
    }
    check(found->range.begin < found->range.end && found->range.end <= text.size(), "a range inside the text");
    return {std::string(text.substr(found->range.begin, found->range.end - found->range.begin)), found->when};
  }

  void expect(std::string_view text, std::time_t now, std::string_view said, const When& when, const Clock& clock = k24) {
    g_case = std::string(text);
    const Read got = read(text, now, clock);
    if (got.said != said || got.when != when) {
      std::fprintf(
          stderr, "read \"%s\" %d-%u-%u %ld\n", got.said.c_str(),
          got.when ? static_cast<int>(got.when->date.year()) : 0,
          got.when ? static_cast<unsigned>(got.when->date.month()) : 0U,
          got.when ? static_cast<unsigned>(got.when->date.day()) : 0U,
          got.when && got.when->time ? static_cast<long>(got.when->time->count()) : -1L
      );
    }
    check(got.said == said, "the words of the phrase");
    check(got.when == when, "what it means");
  }

  void refuse(std::string_view text, std::time_t now, const Clock& clock = k24) {
    g_case = std::string(text);
    const Read got = read(text, now, clock);
    check(!got.when, "words without a time");
  }

  const Date kToday = date(2026, 12, 24); // a Thursday

  void everyHour() {
    const std::time_t now = local(kToday, 14, 3, 40);
    for (int hour = 0; hour < 24; ++hour) {
      for (const int minute : {0, 3, 4, 30, 59}) {
        const minutes at(hour * 60 + minute);
        const Date meant = at > minutes(14 * 60 + 3) ? kToday : plus(kToday, 1);
        for (const Clock& clock : {k24, k12}) {
          const std::string time = timeText(at, clock);
          expect("Call Asha " + time, now, time, {meant, at}, clock);
          expect("Call Asha at " + time + ".", now, "at " + time, {meant, at}, clock);
          expect(time + " tomorrow: no", now, time + " tomorrow", {plus(kToday, 1), at}, clock);
          expect("tomorrow " + time, now, "tomorrow " + time, {plus(kToday, 1), at}, clock);
          expect("today, " + time + " call", now, "today, " + time, {kToday, at}, clock);
        }
        const int twelve = (hour + 11) % 12 + 1;
        for (const std::string& half :
             {std::format("{}:{:02}{}", twelve, minute, hour < 12 ? "am" : "pm"),
              std::format("{}:{:02} {}", twelve, minute, hour < 12 ? "a.m." : "p.m."),
              std::format("{}{:02} {}", twelve, minute, hour < 12 ? "AM" : "PM")}) {
          expect("Ring " + half, now, half, {meant, at});
        }
      }
      const std::string bare = std::format("{} {}", (hour + 11) % 12 + 1, hour < 12 ? "am" : "pm");
      expect("gym at " + bare, now, "at " + bare, {hour > 14 ? kToday : plus(kToday, 1), minutes(hour * 60)});
    }
  }

  void everyDayName() {
    static constexpr const char* kDays[] = {"sunday", "Monday", "tuesday", "WEDNESDAY", "thursday", "friday", "saturday"};
    static constexpr const char* kShort[] = {"sun", "Mon", "tue", "wed", "thu", "fri", "sat"};
    for (int from = 0; from < 7; ++from) {
      const Date today = plus(kToday, from);
      const std::time_t now = local(today, 9, 0);
      const unsigned nowDay = std::chrono::weekday(sys_days(today)).c_encoding();
      for (unsigned weekday = 0; weekday < 7; ++weekday) {
        const int away = static_cast<int>((weekday + 7 - nowDay - 1) % 7) + 1;
        const Date meant = plus(today, away);
        expect("Review " + std::string(kDays[weekday]), now, kDays[weekday], {meant, {}});
        expect("on " + std::string(kDays[weekday]) + " 9:30", now, "on " + std::string(kDays[weekday]) + " 9:30",
               {meant, minutes(9 * 60 + 30)});
        expect(std::string(kShort[weekday]) + " 17:00 standup", now, std::string(kShort[weekday]) + " 17:00",
               {meant, minutes(17 * 60)});
        refuse("I " + std::string(kShort[weekday]) + " there", now);
      }
    }
  }

  void datesAndTheYear() {
    static constexpr const char* kMonths[] = {
        "january", "February", "march", "april", "May", "june", "july", "august", "september", "october", "november",
        "December",
    };
    static constexpr const char* kShort[] = {
        "jan", "Feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec",
    };
    const std::time_t now = local(kToday, 14, 0);
    for (unsigned m = 1; m <= 12; ++m) {
      for (const unsigned d : {1U, 3U, 23U, 24U, 25U, 28U}) {
        const int y = date(2026, m, d) < kToday ? 2027 : 2026;
        const std::string number = std::to_string(d);
        expect("Pay " + number + " " + kShort[m - 1], now, number + " " + kShort[m - 1], {date(y, m, d), {}});
        expect("Pay " + std::string(kMonths[m - 1]) + " " + number, now, std::string(kMonths[m - 1]) + " " + number,
               {date(y, m, d), {}});
        expect(number + " " + kShort[m - 1] + " 2031 16:00", now, number + " " + kShort[m - 1] + " 2031 16:00",
               {date(2031, m, d), minutes(16 * 60)});
      }
    }
    expect("3 jan", now, "3 jan", {date(2027, 1, 3), {}});
    expect("Renew on 3 Jan. at 8:00", now, "on 3 Jan. at 8:00", {date(2027, 1, 3), minutes(8 * 60)});
    expect("24 dec 9:00", now, "24 dec 9:00", {kToday, minutes(9 * 60)});
    expect("today 9:00", now, "today 9:00", {kToday, minutes(9 * 60)});
    expect("31 dec 23:59", now, "31 dec 23:59", {date(2026, 12, 31), minutes(23 * 60 + 59)});
    expect("29 feb", now, "29 feb", {date(2028, 2, 29), {}});
    expect("29 feb", local(date(2028, 3, 1), 9, 0), "29 feb", {date(2032, 2, 29), {}});
    expect("tomorrow", local(date(2026, 12, 31), 23, 59), "tomorrow", {date(2027, 1, 1), {}});
    expect("0:30", local(date(2026, 12, 31), 23, 59), "0:30", {date(2027, 1, 1), minutes(30)});
    for (const char* text : {"31 feb", "30 feb", "31 apr", "0 jan", "32 jan", "29 feb 2027", "jan 0"}) {
      refuse(text, now);
    }
  }

  void fromNow() {
    const std::time_t now = local(kToday, 14, 3, 40);
    expect("tea in 20 minutes", now, "in 20 minutes", {kToday, minutes(14 * 60 + 24)});
    expect("tea in 20 mins", local(kToday, 14, 3), "in 20 mins", {kToday, minutes(14 * 60 + 23)});
    expect("in 1 hour", local(kToday, 23, 30), "in 1 hour", {plus(kToday, 1), minutes(30)});
    expect("in 36 hours", local(kToday, 14, 0), "in 36 hours", {date(2026, 12, 26), minutes(2 * 60)});
    expect("in 30 min", local(date(2026, 12, 31), 23, 45), "in 30 min", {date(2027, 1, 1), minutes(15)});
    expect("in 3 days", now, "in 3 days", {date(2026, 12, 27), {}});
    expect("in 2 weeks at 8:00", now, "in 2 weeks at 8:00", {date(2027, 1, 7), minutes(8 * 60)});
    // A count of minutes or hours says its own time.
    expect("in 2 hours 9:00", now, "9:00", {plus(kToday, 1), minutes(9 * 60)});
  }

  // Berlin skips 02:00 to 03:00 on 29 March 2026 and repeats it on 25 October.
  void clockChanges() {
    setenv("TZ", "Europe/Berlin", 1);
    tzset();
    const Date spring = date(2026, 3, 29);
    for (int minute = 0; minute < 60; ++minute) {
      const minutes at(2 * 60 + minute);
      const std::string text = timeText(at, k24);
      expect(text, local(spring, 1, 59), text, {spring, at});
      expect(text, local(spring, 3, 0), text, {plus(spring, 1), at});
      expect("29 mar " + text, local(spring, 0, 30), "29 mar " + text, {spring, at});
    }
    expect("in 1 hour", local(spring, 1, 30), "in 1 hour", {spring, minutes(3 * 60 + 30)});
    const std::time_t first = local(date(2026, 10, 25), 1, 30) + 3600; // 02:30, before the clocks go back
    expect("in 1 hour", first, "in 1 hour", {date(2026, 10, 25), minutes(2 * 60 + 30)});
    expect("tomorrow 2:30", local(date(2026, 3, 28), 12, 0), "tomorrow 2:30", {spring, minutes(150)});
    setenv("TZ", "UTC", 1);
    tzset();
  }

  void lastOneCounts() {
    const std::time_t now = local(kToday, 14, 0);
    expect("tomorrow call about 3 jan", now, "3 jan", {date(2027, 1, 3), {}});
    expect("3 jan or friday", now, "friday", {date(2026, 12, 25), {}});
    expect("9:00 then 16:00", now, "16:00", {kToday, minutes(16 * 60)});
    expect("tomorrow\n16:00", now, "16:00", {kToday, minutes(16 * 60)});
    expect("tomorrow. 16:00", now, "16:00", {kToday, minutes(16 * 60)});
    expect("Call Asha tomorrow 4 pm", now, "tomorrow 4 pm", {date(2026, 12, 25), minutes(16 * 60)});
    expect("Call Asha, tomorrow at 4 pm, about it", now, "tomorrow at 4 pm", {date(2026, 12, 25), minutes(16 * 60)});
    expect("café (friday 9:30)", now, "friday 9:30", {date(2026, 12, 25), minutes(9 * 60 + 30)});

    const PhraseWords words = english();
    const std::string text = "call 3 jan, tomorrow 4 pm";
    const auto last = lastPhrase(text, words, k24, now);
    check(last.has_value(), "found");
    std::vector<Range> plain{last->range};
    const auto before = lastPhrase(text, words, k24, now, plain);
    check(before && text.substr(before->range.begin, before->range.end - before->range.begin) == "3 jan",
          "with the last one plain words the one before counts");
    plain.push_back(before->range);
    check(!lastPhrase(text, words, k24, now, plain), "nothing is left");
    check(!lastPhrase("tomorrow 4 pm", words, k24, now, std::vector<Range>{{0, 13}}), "the whole of it is words");
    const auto longer = lastPhrase("tomorrow 4 pm", words, k24, now, std::vector<Range>{{0, 8}});
    check(longer && longer->range == Range{9, 13}, "a time typed after plain words still counts");
  }

  void bareHours() {
    const std::time_t now = local(kToday, 14, 0);
    const Date next = plus(kToday, 1);
    for (int hour = 0; hour < 24; ++hour) {
      const minutes meant(60 * (hour >= 1 && hour <= 6 ? hour + 12 : hour));
      const std::string at = "at " + std::to_string(hour);
      for (const Clock& clock : {k24, k12}) {
        expect("call mum tomorrow " + at, now, "tomorrow " + at, {next, meant}, clock);
        expect("call mum " + at + " tomorrow", now, at + " tomorrow", {next, meant}, clock);
      }
      // Today it is the next one that comes.
      const minutes today = hour >= 1 && hour < 12 && hour + 12 > 14 ? minutes(60 * (hour + 12)) : meant;
      expect("today " + at, now, "today " + at, {kToday, today});
    }
    expect("today at 9", local(kToday, 8, 0), "today at 9", {kToday, minutes(9 * 60)});
    expect("tomorrow at 04", now, "tomorrow at 04", {next, minutes(4 * 60)});
    expect("friday at 4, bring the plan", now, "friday at 4", {next, minutes(16 * 60)});
    expect("3 jan at 10 about rent", now, "3 jan at 10", {date(2027, 1, 3), minutes(10 * 60)});
    expect("in 3 days at 5", now, "in 3 days at 5", {plus(kToday, 3), minutes(17 * 60)});
    // An address, a count, and words that only look like a day keep their number.
    expect("tomorrow at 4 Baker Street", now, "tomorrow", {next, {}});
    expect("tomorrow at 24", now, "tomorrow", {next, {}});
    expect("tomorrow 4", now, "tomorrow", {next, {}});
    expect("tomorrow at 1630", now, "tomorrow", {next, {}});
    refuse("the sun at 4", now);
  }

  void rangesMove() {
    g_case = "ranges";
    const Range word{5, 9};
    check(movedRange(word, "call 9:00 x", "call 9:00 xy") == word, "typed after");
    check(movedRange(word, "call 9:00", "call 9:00 more") == word, "appended");
    check(movedRange(word, "call 9:00", "do call 9:00") == Range{8, 12}, "typed before");
    check(movedRange(word, "call 9:00", "cl 9:00") == Range{3, 7}, "deleted before");
    check(!movedRange(word, "call 9:00", "call 19:00"), "touched at its start");
    check(!movedRange(word, "call 9:00", "call 9:0"), "a letter of it deleted");
    check(!movedRange(word, "call 9:00", ""), "everything deleted");
  }

  void wordsStayWords() {
    const std::time_t now = local(kToday, 14, 0);
    for (const char* text : {
             "", "   ", "4", "16", "1630", "2026", "24", "at 4", "at 16", "at 1630", "in 3", "in minutes",
             "in 3 apples", "in a week", "3 people in the room", "room 1204", "pm me", "you may go", "we march on",
             "the sun", "I sat down", "sun and sat", "mon ami", "24:00", "4:5", "16:60", "13 pm", "0 am", "version 4.30",
             "score 3-1", "at the door", "on the way", "tomorrows", "todays paper", "mondays", "jan", "the 3rd",
             "may", "3 jans", "$4 pm2", "a:30", "12345:00", "in 99999 minutes",
         }) {
      refuse(text, now);
      refuse(text, now, k12);
    }
    // A number beside a month, a unit or "pm" is a time, so the sentences have either numbers or those words.
    static const std::vector<std::string> kShared{
        "call", "Asha", "buy", "at", "on", "the", "of", "a", "and", "sun", "sat", "milk,", "plan.", "(later)",
        "ünïcode", "#key", "-", "—", "…", "@home",
    };
    static const std::vector<std::string> kNumbers{"4", "16", "1204", "2026", "x=1", "3rd", "4th", "24/7", "v2.0"};
    static const std::vector<std::string> kUnits{"in", "may", "march", "mar", "week", "day", "hour", "pm", "am"};
    std::mt19937 random(20261224);
    for (int round = 0; round < 20000; ++round) {
      const std::vector<std::string>& others = round % 2 == 0 ? kNumbers : kUnits;
      std::string text;
      const int count = static_cast<int>(random() % 8);
      for (int i = 0; i < count; ++i) {
        const std::vector<std::string>& from = random() % 2 == 0 ? kShared : others;
        text += from[random() % from.size()];
        text += random() % 9 == 0 ? "\n" : " ";
      }
      refuse(text, now);
    }
  }

} // namespace

TEST_MAIN(notes_phrase) {
  std::setlocale(LC_ALL, "C.UTF-8");
  setenv("TZ", "UTC", 1);
  tzset();
  everyHour();
  everyDayName();
  datesAndTheYear();
  fromNow();
  lastOneCounts();
  bareHours();
  rangesMove();
  wordsStayWords();
  clockChanges();
  std::puts("notes_phrase: ok");
  return 0;
}
