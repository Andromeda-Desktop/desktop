#include "shell/desktop/cards/day_card_model.h"

#include "calendar/calendar_view.h"
#include "i18n/i18n.h"
#include "time/time_format.h"
#include "util/string_utils.h"

#include <algorithm>
#include <ctime>
#include <format>
#include <set>

namespace desktop_cards {

  namespace {

    using desktop_widgets::WidgetSize;
    using std::chrono::minutes;
    using TimePoint = std::chrono::system_clock::time_point;

    constexpr int kFirstHour = 8;
    constexpr int kLastHour = 20;
    // The timeline is redrawn when its now line has moved about one logical px of the mockup's 280.
    constexpr int kTimelineSteps = 240;
    constexpr std::size_t kRows = 3;
    // A month of six weeks leaves room for one event less.
    constexpr std::size_t kRowsSixWeeks = 2;
    constexpr std::size_t kDots = 3;
    // The mockup's colours, for calendars that name none.
    constexpr std::array<const char*, 3> kCalendarColors{"#c9bcff", "#9fe3c4", "#ffd9a0"};

    std::tm localTm(TimePoint time) {
      const std::time_t raw = std::chrono::system_clock::to_time_t(time);
      std::tm tm{};
      localtime_r(&raw, &tm);
      return tm;
    }

    // Local midnight `days` after the day that holds `time`; the calendar normalizes the day, so DST days stay whole.
    TimePoint dayStart(TimePoint time, int days = 0) {
      std::tm tm = localTm(time);
      tm.tm_hour = 0;
      tm.tm_min = 0;
      tm.tm_sec = 0;
      tm.tm_mday += days;
      tm.tm_isdst = -1;
      return std::chrono::system_clock::from_time_t(std::mktime(&tm));
    }

    calendar_view::Date dateOf(const std::tm& tm) {
      return {.year = tm.tm_year + 1900, .month = tm.tm_mon, .day = tm.tm_mday};
    }

    std::chrono::sys_days sysDays(calendar_view::Date date) {
      return std::chrono::sys_days{
          std::chrono::year{date.year} / std::chrono::month{static_cast<unsigned>(date.month + 1)}
          / std::chrono::day{static_cast<unsigned>(date.day)}
      };
    }

    std::chrono::sys_days sysDaysOfKey(int key) {
      return sysDays({.year = key / 10000, .month = key / 100 % 100 - 1, .day = key % 100});
    }

    std::tm tmOf(std::chrono::sys_days day) {
      const std::chrono::year_month_day ymd{day};
      std::tm tm{};
      tm.tm_year = static_cast<int>(ymd.year()) - 1900;
      tm.tm_mon = static_cast<int>(static_cast<unsigned>(ymd.month())) - 1;
      tm.tm_mday = static_cast<int>(static_cast<unsigned>(ymd.day()));
      tm.tm_wday = static_cast<int>(std::chrono::weekday{day}.c_encoding());
      return tm;
    }

    std::string clockText(TimePoint time, bool hour24) {
      return formatStrftime(hour24 ? "%H:%M" : "%-I:%M %p", localTm(time));
    }

    struct Event {
      const CalendarEvent* source = nullptr;
      int firstDay = 0;
      int lastDay = 0;
      std::string color;

      [[nodiscard]] bool covers(int day) const { return firstDay <= day && day <= lastDay; }
      [[nodiscard]] bool allDay() const { return source->allDay; }
      [[nodiscard]] TimePoint start() const { return source->start; }
      [[nodiscard]] TimePoint end() const { return std::max(source->end, source->start); }
      [[nodiscard]] const std::string& title() const { return source->title; }
    };

    // Everything a card reads about the events: declined ones left out, in the order they happen.
    struct Day {
      std::vector<Event> events;
      int today = 0;
      int tomorrow = 0;
      std::chrono::sys_days todayDays;
      TimePoint now;
      bool hour24 = true;

      [[nodiscard]] bool ended(const Event& event) const { return calendar_view::eventPassed(*event.source, now); }
    };

    Day dayOf(const DayInput& input) {
      Day day;
      day.now = input.now;
      day.hour24 = input.hour24;
      const std::tm now = localTm(input.now);
      day.today = calendar_view::dateKey(dateOf(now));
      day.tomorrow = calendar_view::dateKey(dateOf(localTm(dayStart(input.now, 1))));
      day.todayDays = sysDays(dateOf(now));

      std::set<std::string> calendars;
      for (const CalendarEvent& event : input.events) {
        calendars.insert(event.calendarName);
      }
      for (const CalendarEvent& event : input.events) {
        if (event.declined) {
          continue;
        }
        const auto [first, last] = calendar_view::eventDayRange(event);
        std::string color = event.colorHex;
        if (color.empty()) {
          const auto index =
              static_cast<std::size_t>(std::distance(calendars.begin(), calendars.find(event.calendarName)));
          color = kCalendarColors[index % kCalendarColors.size()];
        }
        day.events.push_back({&event, first, last, std::move(color)});
      }
      std::ranges::stable_sort(day.events, [](const Event& a, const Event& b) {
        if (a.start() != b.start()) {
          return a.start() < b.start();
        }
        return a.title() < b.title();
      });
      return day;
    }

    // What the small and medium cards are about.
    struct Focus {
      enum class Kind : std::uint8_t { Today, AllDay, Tomorrow, Free };
      Kind kind = Kind::Free;
      const Event* event = nullptr;
      const Event* after = nullptr;
      int count = 0;
    };

    Focus focusOf(const Day& day) {
      Focus focus;
      std::vector<const Event*> timed;
      std::vector<const Event*> allDay;
      std::vector<const Event*> tomorrow;
      int todayCount = 0;
      for (const Event& event : day.events) {
        if (event.covers(day.today)) {
          ++todayCount;
          if (!day.ended(event)) {
            (event.allDay() ? allDay : timed).push_back(&event);
          }
        }
        if (event.covers(day.tomorrow) && !day.ended(event)) {
          tomorrow.push_back(&event);
        }
      }
      // The next event that begins after today, for a card with nothing left today.
      const auto later = [&day](const Event* skip) -> const Event* {
        for (const Event& event : day.events) {
          if (&event != skip && !event.covers(day.today) && event.firstDay > day.today) {
            return &event;
          }
        }
        return nullptr;
      };

      if (!timed.empty()) {
        focus = {Focus::Kind::Today, timed[0], timed.size() > 1 ? timed[1] : nullptr, todayCount};
      } else if (!allDay.empty()) {
        focus = {Focus::Kind::AllDay, allDay[0], allDay.size() > 1 ? allDay[1] : later(allDay[0]), todayCount};
      } else if (todayCount > 0 && !tomorrow.empty()) {
        focus = {
            Focus::Kind::Tomorrow, tomorrow[0], tomorrow.size() > 1 ? tomorrow[1] : nullptr,
            static_cast<int>(tomorrow.size())
        };
      } else {
        focus.after = later(nullptr);
      }
      return focus;
    }

    // "tomorrow", a weekday within the week, else a date; a column of times abbreviates what a sentence spells out.
    std::string dayWord(const Day& day, int key, bool column) {
      const std::chrono::sys_days date = sysDaysOfKey(key);
      const auto ahead = (date - day.todayDays).count();
      if (ahead == 1) {
        return i18n::tr(column ? "desktop-widgets.cards.day.tomorrow" : "desktop-widgets.cards.day.tomorrow-lower");
      }
      return formatStrftime(ahead > 1 && ahead < 7 ? (column ? "%a" : "%A") : "%-d %b", tmOf(date));
    }

    // "Dentist tomorrow, 09:00".
    std::string upcomingText(const Day& day, const Event& event) {
      const std::string when = dayWord(day, event.firstDay, false);
      if (event.allDay()) {
        return i18n::tr("desktop-widgets.cards.day.upcoming-day", "title", event.title(), "day", when);
      }
      return i18n::tr(
          "desktop-widgets.cards.day.upcoming", "title", event.title(), "day", when, "time",
          clockText(event.start(), day.hour24)
      );
    }

    std::string thenText(const Day& day, const Event& event) {
      if (event.allDay()) {
        return i18n::tr("desktop-widgets.cards.day.then-title", "title", event.title());
      }
      return i18n::tr(
          "desktop-widgets.cards.day.then", "title", event.title(), "time", clockText(event.start(), day.hour24)
      );
    }

    // Whole minutes until `start`, rounded up.
    long minutesUntil(TimePoint now, TimePoint start) { return std::chrono::ceil<minutes>(start - now).count(); }

    std::string tomorrowText(const Day& day, const Event& event) {
      if (event.allDay()) {
        return i18n::tr("desktop-widgets.cards.day.tomorrow");
      }
      return i18n::tr("desktop-widgets.cards.day.tomorrow-at", "time", clockText(event.start(), day.hour24));
    }

    void smallLines(const Day& day, const Focus& focus, DayCardData& card) {
      if (focus.kind == Focus::Kind::Free) {
        card.smallTitle = i18n::tr("desktop-widgets.cards.day.free");
        card.smallWhen = focus.after != nullptr ? upcomingText(day, *focus.after) : std::string{};
        return;
      }
      const Event& event = *focus.event;
      card.smallTitle = event.title();
      card.smallColor = event.color;
      switch (focus.kind) {
      case Focus::Kind::Today: {
        card.soon = true;
        const std::string time = clockText(event.start(), day.hour24);
        if (event.start() <= day.now) {
          card.smallWhen = i18n::tr("desktop-widgets.cards.day.time-now", "time", time);
          return;
        }
        const long left = minutesUntil(day.now, event.start());
        if (left > 60) {
          card.smallWhen = time;
        } else if (day.hour24) {
          card.smallWhen = i18n::tr("desktop-widgets.cards.day.time-in", "time", time, "minutes", left);
        } else {
          // A 12-hour time and the countdown do not fit the small card together.
          card.smallWhen = i18n::tr("desktop-widgets.cards.day.in-minutes", "minutes", left);
        }
        return;
      }
      case Focus::Kind::AllDay:
        card.smallWhen = i18n::tr("desktop-widgets.cards.day.all-day");
        return;
      case Focus::Kind::Tomorrow:
        card.smallWhen = tomorrowText(day, event);
        return;
      case Focus::Kind::Free:
        return;
      }
    }

    void mediumLines(const Day& day, const Focus& focus, DayCardData& card) {
      const std::string count = focus.count > 0 ? i18n::trp("desktop-widgets.cards.day.events", focus.count) : "";
      switch (focus.kind) {
      case Focus::Kind::Today: {
        const Event& event = *focus.event;
        card.title = event.title();
        if (event.start() <= day.now) {
          card.caption = i18n::tr("desktop-widgets.cards.day.until", "time", clockText(event.end(), day.hour24));
          card.countdown = i18n::tr("desktop-widgets.cards.day.now");
        } else {
          card.caption = i18n::tr("desktop-widgets.cards.day.next", "time", clockText(event.start(), day.hour24));
          const long left = minutesUntil(day.now, event.start());
          card.countdown = left <= 60 ? i18n::tr("desktop-widgets.cards.day.in-minutes", "minutes", left) : count;
        }
        card.after = focus.after != nullptr ? thenText(day, *focus.after) : std::string{};
        return;
      }
      case Focus::Kind::AllDay:
        card.caption = i18n::tr("desktop-widgets.cards.day.today");
        card.title = focus.event->title();
        card.countdown = count;
        if (focus.after != nullptr) {
          card.after =
              focus.after->covers(day.today) ? thenText(day, *focus.after) : upcomingText(day, *focus.after);
        }
        return;
      case Focus::Kind::Tomorrow:
        card.caption = tomorrowText(day, *focus.event);
        card.title = focus.event->title();
        card.countdown = count;
        card.after = focus.after != nullptr ? thenText(day, *focus.after) : std::string{};
        return;
      case Focus::Kind::Free:
        card.caption = std::format("{} {}", card.weekday, card.dayNumber);
        card.title = i18n::tr("desktop-widgets.cards.day.free");
        card.after = focus.after != nullptr ? upcomingText(day, *focus.after) : std::string{};
        return;
      }
    }

    // Wall clock minutes of `time` on the day `key`, held to that day.
    int minutesOnDay(TimePoint time, int key) {
      const std::tm tm = localTm(time);
      const int date = calendar_view::dateKey(dateOf(tm));
      if (date != key) {
        return date < key ? 0 : 24 * 60;
      }
      return tm.tm_hour * 60 + tm.tm_min;
    }

    // The shown hours: the mockup's, widened in steps that keep the labels on whole hours when an event lies outside.
    std::pair<int, int> shownHours(int earliest, int latest) {
      static constexpr std::array<std::pair<int, int>, 4> kRanges{{{kFirstHour, kLastHour}, {8, 24}, {6, 22}, {4, 20}}};
      for (const auto& [first, last] : kRanges) {
        if (earliest >= first * 60 && latest <= last * 60) {
          return {first, last};
        }
      }
      return {0, 24};
    }

    int timelineDay(const Day& day, const Focus& focus) {
      return focus.kind == Focus::Kind::Tomorrow ? day.tomorrow : day.today;
    }

    std::pair<int, int> timelineHours(const Day& day, int key) {
      int earliest = kFirstHour * 60;
      int latest = kLastHour * 60;
      for (const Event& event : day.events) {
        if (!event.allDay() && event.covers(key)) {
          const int from = minutesOnDay(event.start(), key);
          const int to = minutesOnDay(event.end(), key);
          if (to > from) {
            earliest = std::min(earliest, from);
            latest = std::max(latest, to);
          }
        }
      }
      return shownHours(earliest, latest);
    }

    DayTimeline timeline(const Day& day, const Focus& focus) {
      DayTimeline line;
      const int key = timelineDay(day, focus);
      std::tie(line.firstHour, line.lastHour) = timelineHours(day, key);
      const int start = line.firstHour * 60;
      const int span = (line.lastHour - line.firstHour) * 60;
      const auto share = [start, span](int minute) {
        return std::clamp(static_cast<float>(minute - start) / static_cast<float>(span), 0.0F, 1.0F);
      };
      for (const Event& event : day.events) {
        if (event.allDay() || !event.covers(key)) {
          continue;
        }
        const float from = share(minutesOnDay(event.start(), key));
        const float to = share(minutesOnDay(event.end(), key));
        if (to > from) {
          line.bars.push_back({from, to, event.color});
        }
      }
      if (key == day.today) {
        const std::tm now = localTm(day.now);
        const int step = span / kTimelineSteps;
        const int since = now.tm_hour * 60 + now.tm_min - start;
        if (since >= 0 && since <= span) {
          line.now = share(start + since / step * step);
        }
      }
      for (std::size_t i = 0; i < kDayHourLabels; ++i) {
        std::tm hour{};
        hour.tm_hour = (line.firstHour + static_cast<int>(i) * (line.lastHour - line.firstHour) / 4) % 24;
        line.hours[i] = formatStrftime(day.hour24 ? "%H" : "%-I %p", hour);
      }
      return line;
    }

    std::string rowWhen(const Day& day, const Event& event) {
      const int shown = std::max(event.firstDay, day.today);
      if (shown == day.today) {
        if (event.allDay()) {
          return i18n::tr("desktop-widgets.cards.day.all-day");
        }
        if (event.start() <= day.now) {
          return i18n::tr("desktop-widgets.cards.day.now");
        }
        return clockText(event.start(), day.hour24);
      }
      const std::string name = dayWord(day, shown, true);
      return event.allDay() ? name : std::format("{} {}", name, clockText(event.start(), day.hour24));
    }

    void month(const DayInput& input, const Day& day, DayCardData& card) {
      const std::tm now = localTm(input.now);
      card.month = formatStrftime("%B", now);
      card.year = formatStrftime("%Y", now);
      const int firstDayOfWeek = ((input.firstDayOfWeek % 7) + 7) % 7;
      for (std::size_t i = 0; i < card.weekdays.size(); ++i) {
        std::tm tm{};
        tm.tm_wday = (firstDayOfWeek + static_cast<int>(i)) % 7;
        card.weekdays[i] = StringUtils::truncateUtf8CodePoints(formatStrftime("%a", tm), 1);
      }
      const std::chrono::year_month_day today{day.todayDays};
      const std::chrono::sys_days first{today.year() / today.month() / std::chrono::day{1}};
      const std::chrono::year_month_day_last last{today.year() / today.month() / std::chrono::last};
      const int days = static_cast<int>(static_cast<unsigned>(last.day()));
      const int offset =
          (static_cast<int>(std::chrono::weekday{first}.c_encoding()) - firstDayOfWeek + 7) % 7;
      card.weeks = (offset + days + 6) / 7;
      for (int number = 1; number <= days; ++number) {
        const std::chrono::sys_days date = first + std::chrono::days{number - 1};
        const std::tm tm = tmOf(date);
        const int key = calendar_view::dateKey(dateOf(tm));
        DayCell cell{
            .day = number,
            .column = (offset + number - 1) % 7,
            .row = (offset + number - 1) / 7,
            .past = key < day.today,
            .today = key == day.today,
            .colors = {},
            .name = formatStrftime("%-d %B", tm),
            .date = formatStrftime("%Y-%m-%d", tm),
        };
        int count = 0;
        for (const Event& event : day.events) {
          if (!event.covers(key)) {
            continue;
          }
          ++count;
          if (cell.colors.size() < kDots && !std::ranges::contains(cell.colors, event.color)) {
            cell.colors.push_back(event.color);
          }
        }
        if (count > 0) {
          cell.name = i18n::trp("desktop-widgets.cards.day.day-events", count, "date", cell.name);
        }
        card.cells.push_back(std::move(cell));
      }

      const std::size_t rows = card.weeks >= 6 ? kRowsSixWeeks : kRows;
      std::vector<const Event*> upcoming;
      for (const Event& event : day.events) {
        if (!day.ended(event)) {
          upcoming.push_back(&event);
        }
      }
      // By the day each one shows under: what began before today counts as today.
      std::ranges::stable_sort(upcoming, {}, [&day](const Event* event) {
        return std::max(event->firstDay, day.today);
      });
      for (const Event* event : upcoming) {
        if (card.rows.size() == rows) {
          break;
        }
        const bool soon =
            card.rows.empty() && !event->allDay() && std::max(event->firstDay, day.today) == day.today;
        card.rows.push_back({event->title(), rowWhen(day, *event), event->color, soon});
      }
    }

    std::string staleText(const DayInput& input, const Day& day) {
      bool failed = false;
      std::optional<TimePoint> since;
      for (const DayAccount& account : input.accounts) {
        if (!account.failed) {
          continue;
        }
        failed = true;
        if (account.lastSynced.has_value()) {
          since = since.has_value() ? std::min(*since, *account.lastSynced) : *account.lastSynced;
        }
      }
      if (!failed) {
        return {};
      }
      if (!since.has_value()) {
        return i18n::tr("desktop-widgets.cards.day.not-updated");
      }
      const std::tm tm = localTm(*since);
      const std::string time = calendar_view::dateKey(dateOf(tm)) == day.today ? clockText(*since, day.hour24)
                                                                               : formatStrftime("%-d %b", tm);
      return i18n::tr("desktop-widgets.cards.day.from", "time", time);
    }

    DayState stateOf(const DayInput& input) {
      if (!input.enabled || input.accounts.empty()) {
        return DayState::NoAccount;
      }
      // A free day is only said of an account that has synced.
      const bool synced = !input.events.empty()
          || (input.loaded
              && std::ranges::any_of(input.accounts, [](const DayAccount& a) { return a.lastSynced.has_value(); }));
      if (synced) {
        return DayState::Ready;
      }
      return std::ranges::any_of(input.accounts, &DayAccount::failed) ? DayState::Unavailable : DayState::Loading;
    }

  } // namespace

  DayCardData dayCard(const DayInput& input, WidgetSize size) {
    DayCardData card;
    card.state = stateOf(input);
    switch (card.state) {
    case DayState::NoAccount:
      card.notice = {
          .symbol = "calendar",
          .title = i18n::tr("desktop-widgets.cards.day.no-account-title"),
          .line = i18n::tr("desktop-widgets.cards.day.no-account-line"),
          .button = i18n::tr("desktop-widgets.cards.day.add-account"),
      };
      return card;
    case DayState::Loading:
      card.notice = {
          .symbol = "calendar",
          .title = i18n::tr("desktop-widgets.cards.day.loading-title"),
          .line = i18n::tr("desktop-widgets.cards.day.loading-line"),
          .button = {},
      };
      return card;
    case DayState::Unavailable: {
      const auto failed = std::ranges::find_if(input.accounts, &DayAccount::failed);
      card.notice = {
          .symbol = "calendar",
          .title = i18n::tr("desktop-widgets.cards.day.unavailable-title"),
          .line = failed->reason,
          .button = i18n::tr("desktop-widgets.cards.day.open-settings"),
      };
      return card;
    }
    case DayState::Ready:
      break;
    }

    const Day day = dayOf(input);
    const std::tm now = localTm(input.now);
    card.stale = staleText(input, day);
    card.weekday = formatStrftime("%A", now);
    card.dayNumber = formatStrftime("%-d", now);
    if (size == WidgetSize::Large) {
      month(input, day, card);
      return card;
    }
    const Focus focus = focusOf(day);
    if (size == WidgetSize::Medium) {
      mediumLines(day, focus, card);
      card.timeline = timeline(day, focus);
    } else {
      smallLines(day, focus, card);
    }
    return card;
  }

  std::optional<std::chrono::milliseconds> dayNextChange(const DayInput& input, WidgetSize size) {
    if (stateOf(input) != DayState::Ready) {
      return std::nullopt;
    }
    const Day day = dayOf(input);
    TimePoint next = dayStart(input.now, 1);
    const auto at = [&next, &input](TimePoint time) {
      if (time > input.now) {
        next = std::min(next, time);
      }
    };
    for (const Event& event : day.events) {
      at(event.start());
      if (!event.allDay()) {
        at(event.end());
      }
    }
    if (size != WidgetSize::Large) {
      const Focus focus = focusOf(day);
      if (focus.kind == Focus::Kind::Today && focus.event->start() > input.now) {
        // The countdown begins an hour ahead and then steps once a minute, counted back from the start.
        const long left = minutesUntil(input.now, focus.event->start());
        at(focus.event->start() - minutes{std::min(left, 61L) - 1});
      }
      if (size == WidgetSize::Medium && timelineDay(day, focus) == day.today) {
        const auto [first, last] = timelineHours(day, day.today);
        const int start = first * 60;
        const int span = (last - first) * 60;
        const int step = span / kTimelineSteps;
        const std::tm now = localTm(input.now);
        const int since = now.tm_hour * 60 + now.tm_min - start;
        const int wait = since < 0 ? -since : (since < span ? step - since % step : 0);
        if (wait > 0) {
          at(input.now + minutes{wait} - std::chrono::seconds{now.tm_sec});
        }
      }
    }
    // Just past the moment, so an event that ends then counts as ended.
    return std::chrono::ceil<std::chrono::milliseconds>(next - input.now) + std::chrono::milliseconds{1};
  }

} // namespace desktop_cards
