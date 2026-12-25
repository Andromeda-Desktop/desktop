#include "time_words.h"

#include "i18n/i18n.h"
#include "time_data.h"

#include <algorithm>
#include <bit>
#include <format>

namespace time_words {

  using namespace time_rules;
  using std::chrono::days;
  using std::chrono::local_days;

  std::string tr(std::string_view key) { return i18n::tr("time." + std::string(key)); }

  std::string clock(const std::string& zone, std::int64_t at) { return std::format("{:%R}", localTime(zone, at)); }

  std::string range(const std::string& zone, Span span) {
    return i18n::tr("time.range", "from", clock(zone, span.from), "to", clock(zone, span.to));
  }

  std::string length(std::int64_t seconds) {
    const std::int64_t minutes = (seconds + 30) / kMinute;
    const std::string hours = i18n::tr("time.hours", "count", minutes / 60);
    const std::string rest = i18n::tr("time.minutes", "count", minutes % 60);
    return minutes < 60 ? rest : minutes % 60 == 0 ? hours : hours + " " + rest;
  }

  std::string dayTitle(local_days day) {
    const std::chrono::year_month_day date{day};
    return std::format(
        "{} {} {}", tr(std::format("day.{}", std::chrono::weekday{day}.c_encoding())),
        static_cast<unsigned>(date.day()), tr(std::format("month.{}", static_cast<unsigned>(date.month())))
    );
  }

  std::string weekdayOf(std::int64_t at) {
    return tr(std::format("day.{}", std::chrono::weekday{dayOf({}, at)}.c_encoding()));
  }

  std::string shortDay(local_days day, local_days today) {
    if (day == today) {
      return tr("today");
    }
    if (day == today + days{1}) {
      return tr("tomorrow");
    }
    if (day > today && day < today + days{7}) {
      return tr(std::format("day-short.{}", std::chrono::weekday{day}.c_encoding()));
    }
    const std::chrono::year_month_day date{day};
    return std::format(
        "{} {}", static_cast<unsigned>(date.day()),
        tr(std::format("month-short.{}", static_cast<unsigned>(date.month())))
    );
  }

  std::string dayAndDate(local_days day) {
    const std::chrono::year_month_day date{day};
    const std::chrono::year_month_day today{dayOf({}, std::time(nullptr))};
    const std::string text = std::format(
        "{} {} {}", tr(std::format("day-short.{}", std::chrono::weekday{day}.c_encoding())),
        static_cast<unsigned>(date.day()), tr(std::format("month-short.{}", static_cast<unsigned>(date.month())))
    );
    return date.year() == today.year() ? text : std::format("{} {}", text, static_cast<int>(date.year()));
  }

  std::string monthAndYear(std::chrono::year_month month) {
    return std::format(
        "{} {}", tr(std::format("month.{}", static_cast<unsigned>(month.month()))), static_cast<int>(month.year())
    );
  }

  std::string monthTitle(std::chrono::year_month month) {
    const std::string name = tr(std::format("month.{}", static_cast<unsigned>(month.month())));
    const std::chrono::year_month_day today{dayOf({}, std::time(nullptr))};
    return month.year() == today.year() ? name : std::format("{} {}", name, static_cast<int>(month.year()));
  }

  std::string daysText(std::uint8_t days, int firstWeekday) {
    const auto on = [&](int day) { return (days >> ((day + 7) % 7) & 1U) != 0; };
    const auto name = [](const char* form, int day) { return tr(std::format("{}.{}", form, day % 7)); };
    const int count = std::popcount(static_cast<unsigned>(days & 0x7FU));
    if (count == 0) {
      return tr("alarm.once");
    }
    if (count == 7) {
      return tr("form.repeat-day");
    }
    int start = 0; // of a run of days, also over the end of the week
    while (!on(start) || on(start - 1)) {
      ++start;
    }
    if (count == 1) {
      return i18n::tr("time.form.repeat-week", "day", name("day", start));
    }
    int run = 1;
    while (on(start + run)) {
      ++run;
    }
    if (run == count && count > 2) {
      return i18n::tr("time.range", "from", name("day", start), "to", name("day", start + count - 1));
    }
    std::string text;
    for (int i = 0; i < 7; ++i) {
      if (on(firstWeekday + i)) {
        text += (text.empty() ? "" : ", ") + name("day-short", firstWeekday + i);
      }
    }
    return text;
  }

  std::string whoOf(const City& city) { return city.who.empty() ? city.name : city.who; }

  Story hourStory(std::span<const City> cities, Span day, Span hour, std::span<const TimeEvent> events) {
    Story story;
    // Awake for all of the hour, not only when it starts.
    const auto sleeps = [&](const City& city) {
      return std::ranges::none_of(awake(city, hour), [&](const Span& span) { return span == hour; });
    };
    std::vector<const City*> asleep;
    for (const City& city : cities) {
      if (sleeps(city)) {
        asleep.push_back(&city);
      }
    }
    const std::vector<Span> spans = together(cities, day);
    const auto name = [&](const City& city) { return &city == cities.data() ? tr("you-in") : city.name; };
    if (asleep.empty()) {
      story.works = true;
      const auto around =
          std::ranges::find_if(spans, [&](const Span& span) { return span.from <= hour.from && span.to >= hour.to; });
      const Span whole = around != spans.end() ? *around : hour;
      const bool only = spans.size() == 1 && whole.length() == kHour;
      story.title = i18n::tr(only ? "time.story.only" : "time.story.all", "time", range({}, whole));
    } else if (asleep.size() == 1) {
      story.title = i18n::tr(
          asleep.front() == cities.data() ? "time.story.you-asleep" : "time.story.one-asleep", "time", range({}, hour),
          "name", name(*asleep.front())
      );
    } else if (asleep.size() == 2) {
      story.title = i18n::tr(
          "time.story.two-asleep", "time", range({}, hour), "first", name(*asleep[0]), "second", name(*asleep[1])
      );
    } else {
      story.title = i18n::tr("time.story.many-asleep", "time", range({}, hour), "count", asleep.size());
    }

    const auto clash = std::ranges::find_if(events, [&](const TimeEvent& event) {
      return !event.allDay && event.span.from < hour.to && event.span.to > hour.from;
    });
    story.note = clash == events.end()
        ? tr("story.free")
        : i18n::tr("time.story.overlaps", "event", clash->title, "time", clock({}, clash->span.to));
    if (!story.works && !spans.empty()) {
      story.note += " " + i18n::tr("time.story.better", "time", range({}, spans.front()));
    } else if (!story.works) {
      story.note += " " + tr("story.never");
    }
    return story;
  }

} // namespace time_words
