#include "i18n/i18n.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "time_pages.h"
#include "time_parts.h"
#include "time_words.h"
#include "ui/builders.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <ctime>
#include <iterator>
#include <utility>

using namespace time_rules;
using namespace time_words;
using std::chrono::days;
using std::chrono::local_days;
using time_parts::ink;
using time_parts::onInk;
using time_parts::Sheet;

namespace {

  constexpr float kNames = 30.0F;  // the days of the week
  constexpr float kNumber = 36.0F; // the top of a day, with its number
  constexpr float kLine = 22.0F;   // one event
  constexpr float kLeast = 86.0F;  // a day with room for two of them

} // namespace

void TimePages::bar(Sheet& sheet, const TimeEvent& event, float x, float y, float width, std::int64_t now) const {
  const float s = m_scale;
  const bool over = event.span.to <= now;
  const bool grey = over || event.quiet;
  constexpr float kHigh = 20.0F;
  sheet.box(
      x, y, width, kHigh, Tokens::radiusR8,
      grey ? time_parts::covering(over ? ColorRole::Fill1 : ColorRole::Fill3) : ink(), 2
  );
  sheet.text(
      x + 8.0F, y + kHigh / 2.0F, event.title,
      {.size = Tokens::typeFootnote.size,
       .weight = FontWeight::SemiBold,
       .color = over ? colorSpecFromRole(ColorRole::Label2)
           : grey    ? colorSpecFromRole(ColorRole::Label1)
                     : onInk()},
      std::max(width - 14.0F, 8.0F), TextAlign::Start, 3
  );
  sheet.add(
      time_parts::target(
          {.width = width,
           .height = kHigh,
           .radius = Tokens::radiusR8,
           .name = event.title + ", " + dayTitle(dayOf({}, event.span.from)),
           .tooltip = event.title,
           .onClick = [this, event] { m_actions.edit(event); }},
          s
      ),
      x, y, 4
  );
}

void TimePages::more(Sheet& sheet, int count, local_days day, float x, float y, float width) const {
  constexpr float kHigh = 20.0F;
  sheet.text(
      x + 8.0F, y + kHigh / 2.0F, i18n::tr("time.month-page.more", "count", count),
      {.size = Tokens::typeFootnote.size, .weight = FontWeight::Medium, .color = colorSpecFromRole(ColorRole::Label2)},
      std::max(width - 14.0F, 8.0F), TextAlign::Start, 3
  );
  sheet.add(
      time_parts::target(
          {.width = width,
           .height = kHigh,
           .radius = Tokens::radiusR8,
           .name = i18n::tr("time.month-page.more", "count", count),
           .tooltip = {},
           .onClick = [this, day] { m_actions.show(day); }},
          m_scale
      ),
      x, y, 4
  );
}

local_days TimePages::monthStart(local_days day, bool nepali, int by) const {
  if (nepali) {
    if (const auto date = m_data.nepali(day)) {
      local_days start = day - days{date->day - 1};
      for (; by < 0; ++by) {
        const auto before = m_data.nepali(start - days{1});
        if (!before.has_value()) {
          break;
        }
        start -= days{before->day};
      }
      for (; by > 0; --by) {
        // The next month begins 29 to 32 days on.
        local_days next = start + days{29};
        while (next < start + days{33} && m_data.nepali(next).value_or(NepaliDay{.day = 1}).day != 1) {
          next += days{1};
        }
        start = next;
      }
      return start;
    }
  }
  const std::chrono::year_month_day date{day};
  return local_days{(date.year() / date.month() + std::chrono::months{by}) / std::chrono::day{1}};
}

std::unique_ptr<Node> TimePages::month(
    local_days day, const Field& shown, int firstWeekday, bool nepali, float width, float height, float scale
) {
  m_scale = scale;
  const float s = scale;
  const std::int64_t now = std::time(nullptr);
  const local_days today = dayOf({}, now);
  const bool hasNepali = m_data.nepali(day).has_value();
  nepali = nepali && hasNepali;
  const local_days start = monthStart(day, nepali, 0);
  const local_days end = monthStart(day, nepali, 1);
  const local_days first = weekStart(start, firstWeekday);
  const int weeks = static_cast<int>(((weekStart(end - days{1}, firstWeekday) - first).count()) / 7) + 1;
  const float padding = Tokens::componentPagePadding;
  const float room = width / s - 2.0F * padding;

  // The other calendar says which months of its own these are.
  const auto monthsOf = [&](bool other) {
    const auto name = [&](local_days at) -> std::pair<std::string, int> {
      if (other) {
        const auto date = m_data.nepali(at).value_or(NepaliDay{});
        return {m_data.nepaliMonth(date.month), date.year};
      }
      const std::chrono::year_month_day date{at};
      return {tr(std::format("month.{}", static_cast<unsigned>(date.month()))), static_cast<int>(date.year())};
    };
    const auto [from, fromYear] = name(start);
    const auto [to, toYear] = name(end - days{1});
    if (from == to) {
      return std::format("{} {}", from, fromYear);
    }
    return i18n::tr(
        "time.month-page.both", "from", fromYear == toYear ? from : std::format("{} {}", from, fromYear), "to",
        std::format("{} {}", to, toYear)
    );
  };
  std::string note = hasNepali ? monthsOf(!nepali) + "." : std::string();
  if (start > today + days{364} || end < today - days{364}) {
    note += (note.empty() ? "" : " ") + tr("outside");
  }

  auto page = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * s, .height = height});
  page->setPadding(Tokens::spaceP8 * s, padding * s, 0.0F, padding * s);
  auto around = steps(
      {.before = "month-before",
       .after = "month-after",
       .middle = tr("today"),
       .onBefore = [this, to = monthStart(day, nepali, -1)] { m_actions.month(to); },
       .onMiddle = [this, today] { m_actions.month(today); },
       .onAfter = [this, end] { m_actions.month(end); }},
      &shown
  );
  if (hasNepali && room >= 620.0F && shown.says.empty()) {
    auto both = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP16 * s});
    both->addChild(
        ui::segmented(
            {.options =
                 std::vector<ui::SegmentedOption>{
                     {.label = tr("month-page.english")}, {.label = tr("month-page.nepali")}
                 },
             .selectedIndex = nepali ? 1U : 0U,
             .scale = s,
             .onChange = [this](std::size_t choice) { m_actions.dates(choice == 1); }}
        )
    );
    both->addChild(std::move(around));
    around = std::move(both);
  }
  page->addChild(title(monthsOf(nepali), note, std::move(around)));
  if (m_data.stock() != TimeData::Stock::Ready) {
    page->addChild(closed());
    return page;
  }

  const float used = Tokens::spaceP8 + 58.0F + Tokens::spaceP12 + padding / 2.0F;
  const float cell = std::max(std::floor((height / s - used - kNames) / static_cast<float>(weeks)), kLeast);
  const float column = std::floor(room / 7.0F);
  const auto fits = static_cast<std::size_t>((cell - kNumber) / kLine);
  auto node = ui::node({.width = room * s, .height = (kNames + cell * static_cast<float>(weeks)) * s});
  Sheet sheet(*node, s);
  const ColorSpec line = colorSpecFromRole(ColorRole::Separator);
  const ColorSpec first1 = colorSpecFromRole(ColorRole::Label1);
  const ColorSpec second = colorSpecFromRole(ColorRole::Label2);
  const ColorSpec third = colorSpecFromRole(ColorRole::Label3);
  for (int i = 0; i < 7; ++i) {
    const unsigned weekday = std::chrono::weekday{first + days{i}}.c_encoding();
    const float x = column * static_cast<float>(i);
    sheet.text(
        x + 8.0F, kNames / 2.0F, tr(std::format("{}.{}", column >= 92.0F ? "day" : "day-short", weekday)),
        {.color = second}, column - 12.0F
    );
    if (i > 0) {
      sheet.box(x, kNames, 1.0F, cell * static_cast<float>(weeks), 0.0F, line);
    }
  }

  const TimeEvent* next = nullptr;
  const std::vector<TimeEvent> ofToday = m_data.events(dayIn({}, today));
  if (const auto it =
          std::ranges::find_if(ofToday, [&](const TimeEvent& event) { return !event.allDay && event.span.to > now; });
      it != ofToday.end()) {
    next = &*it;
  }

  for (int week = 0; week < weeks; ++week) {
    const local_days sunday = first + days{7 * week};
    const float top = kNames + cell * static_cast<float>(week);
    sheet.box(0.0F, top, room, 1.0F, 0.0F, line);

    // Bars take lanes that a timed event of the same day then leaves free.
    const Span whole{.from = dayIn({}, sunday).from, .to = dayIn({}, sunday + days{6}).to};
    std::vector<TimeEvent> bars;
    std::vector<TimeEvent> timed;
    for (const TimeEvent& event : m_data.events(whole)) {
      (event.allDay || event.span.length() >= 24 * kHour ? bars : timed).push_back(event);
    }
    std::vector<Days> covers;
    covers.reserve(bars.size());
    for (const TimeEvent& event : bars) {
      const local_days last = dayOf({}, std::max(event.span.to - 1, event.span.from));
      covers.push_back(
          {.first = std::max(static_cast<int>((dayOf({}, event.span.from) - sunday).count()), 0),
           .last = std::min(static_cast<int>((last - sunday).count()), 6)}
      );
    }
    const std::vector<std::size_t> lanes = lanesOf(covers);
    // How many lines each day needs, to know which days end in "3 more".
    std::array<std::size_t, 7> count{};
    for (std::size_t i = 0; i < bars.size(); ++i) {
      for (int at = covers[i].first; at <= covers[i].last; ++at) {
        ++count[static_cast<std::size_t>(at)];
      }
    }
    for (const TimeEvent& event : timed) {
      const auto at = (dayOf({}, std::max(event.span.from, whole.from)) - sunday).count();
      ++count[static_cast<std::size_t>(std::clamp<std::int64_t>(at, 0, 6))];
    }
    std::array<std::size_t, 7> room7{};
    std::array<std::size_t, 7> drawn{};
    std::array<std::vector<bool>, 7> taken;
    for (std::size_t at = 0; at < 7; ++at) {
      room7[at] = count[at] > fits ? fits - 1 : fits;
      taken[at].assign(fits, false);
    }
    const auto yOf = [&](std::size_t lane) { return top + kNumber + kLine * static_cast<float>(lane); };
    for (std::size_t i = 0; i < bars.size(); ++i) {
      bool open = true;
      for (int at = covers[i].first; at <= covers[i].last; ++at) {
        open = open && lanes[i] < room7[static_cast<std::size_t>(at)];
      }
      if (!open) {
        continue;
      }
      for (int at = covers[i].first; at <= covers[i].last; ++at) {
        taken[static_cast<std::size_t>(at)][lanes[i]] = true;
        ++drawn[static_cast<std::size_t>(at)];
      }
      bar(sheet, bars[i], column * static_cast<float>(covers[i].first) + 4.0F, yOf(lanes[i]),
          column * static_cast<float>(covers[i].last - covers[i].first + 1) - 7.0F, now);
    }

    for (int i = 0; i < 7; ++i) {
      const auto at = static_cast<std::size_t>(i);
      const local_days date = sunday + days{i};
      const float x = column * static_cast<float>(i);
      const bool here = date >= start && date < end;
      const bool isToday = date == today;
      const auto other = m_data.nepali(date);
      const std::chrono::year_month_day english{date};
      const int number =
          nepali && other.has_value() ? other->day : static_cast<int>(static_cast<unsigned>(english.day()));

      auto area = ui::inputArea({.cursorShape = CursorShape::Default});
      area->setFrameSize((column - 1.0F) * s, (cell - 1.0F) * s);
      area->setOnClick([this, date](const InputArea::PointerData&) { m_actions.show(date); });
      area->setAccessible({.role = AccessibleRole::Button, .name = dayTitle(date)});
      sheet.add(std::move(area), x + 1.0F, top + 1.0F, 1);

      if (isToday) {
        sheet.box(x + 5.0F, top + 5.0F, 26.0F, 26.0F, 13.0F, ink());
      }
      sheet.text(
          x + 18.0F, top + 18.0F, std::to_string(number),
          {.size = Tokens::typeBody.size + 1.0F,
           .weight = FontWeight::SemiBold,
           .color = isToday ? onInk()
               : here       ? first1
                            : third},
          26.0F, TextAlign::Center, 1
      );
      if (other.has_value() && column >= 64.0F) {
        // The first of a month has its name.
        std::string small;
        if (nepali) {
          const auto of = static_cast<unsigned>(english.day());
          small = of == 1
              ? std::format("{} 1", tr(std::format("month-short.{}", static_cast<unsigned>(english.month()))))
              : std::to_string(of);
        } else {
          small =
              other->day == 1 && column >= 92.0F ? m_data.nepaliMonth(other->month) + " 1" : std::to_string(other->day);
        }
        const bool name = small.size() > 2;
        sheet.text(
            x + column - 8.0F, top + 18.0F, small,
            {.size = Tokens::typeCaption.size,
             .weight = name ? FontWeight::Medium : FontWeight::Normal,
             .color = name ? first1
                 : here    ? second
                           : third},
            std::min(column - 40.0F, 60.0F), TextAlign::End, 1
        );
      }

      std::vector<TimeEvent> own;
      std::ranges::copy_if(timed, std::back_inserter(own), [&](const TimeEvent& event) {
        return dayOf({}, std::max(event.span.from, whole.from)) == date;
      });
      if (count[at] > fits) {
        // Of a day that is too full, what is still ahead is shown first.
        std::ranges::stable_partition(own, [&](const TimeEvent& event) { return event.span.to > now; });
      }
      std::size_t lane = 0;
      for (const TimeEvent& event : own) {
        while (lane < room7[at] && taken[at][lane]) {
          ++lane;
        }
        if (lane >= room7[at]) {
          break;
        }
        taken[at][lane] = true;
        ++drawn[at];
        const float y = yOf(lane) + 10.0F;
        const bool over = event.span.to <= now;
        const bool blue = next != nullptr && next->same(event) && next->span == event.span;
        const ColorSpec words = blue ? colorSpecFromRole(ColorRole::AccentText) : over ? second : first1;
        if (column >= 76.0F) {
          sheet.symbol(x + 8.0F, y, m_data.sign(event.calendar), 13.0F, words, 2);
        }
        const float left = x + (column >= 76.0F ? 26.0F : 6.0F);
        // The time stands there when the whole name fits beside it.
        const float name = static_cast<float>(event.title.size()) * 6.8F;
        const bool time = left + name + 40.0F <= x + column - 8.0F;
        sheet.text(
            left, y, event.title,
            {.size = Tokens::typeFootnote.size,
             .weight = over ? FontWeight::Normal : FontWeight::Medium,
             .color = words},
            std::max(x + column - 6.0F - left - (time ? 40.0F : 0.0F), 10.0F), TextAlign::Start, 2
        );
        if (time) {
          sheet.text(
              x + column - 8.0F, y, clock({}, event.span.from), {.size = Tokens::typeCaption.size, .color = second},
              36.0F, TextAlign::End, 2
          );
        }
        sheet.add(
            time_parts::target(
                {.width = column - 6.0F,
                 .height = kLine - 1.0F,
                 .radius = Tokens::radiusR8,
                 .name = event.title + ", " + dayTitle(date) + ", " + range({}, event.span),
                 .tooltip = event.title + "\n" + range({}, event.span),
                 .onClick = [this, event] { m_actions.edit(event); }},
                s
            ),
            x + 3.0F, y - kLine / 2.0F, 4
        );
      }
      if (drawn[at] < count[at]) {
        more(
            sheet, static_cast<int>(count[at] - drawn[at]), date, x + (column >= 76.0F ? 18.0F : -2.0F), yOf(fits - 1),
            column - 22.0F
        );
      }
    }
  }

  auto scroll = ui::scrollView(
      {.state = &m_monthScroll,
       .contentScale = s,
       .scrollbarAutoHide = true,
       .viewportPaddingH = 0.0F,
       .viewportPaddingV = 0.0F,
       .flexGrow = 1.0F}
  );
  scroll->content()->addChild(std::move(node));
  page->addChild(std::move(scroll));
  return page;
}
