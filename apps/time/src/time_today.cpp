#include "i18n/i18n.h"
#include "render/scene/accessible.h"
#include "time_pages.h"
#include "time_parts.h"
#include "time_ruler.h"
#include "time_words.h"
#include "ui/builders.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <format>

using namespace time_rules;
using namespace time_words;
using std::chrono::days;
using std::chrono::local_days;
using time_parts::ink;
using time_parts::onInk;
using time_parts::Sheet;

namespace {

  constexpr float kPageMost = 1280.0F;
  // Two columns of plans from this width of the page on.
  constexpr float kTwoColumns = 640.0F;
  // The names beside the rulers, and less of them in a narrow window.
  constexpr float kNames = 148.0F;
  constexpr float kNamesNarrow = 132.0F;
  constexpr float kBand = 72.0F;
  constexpr float kClock = 44.0F;

} // namespace

float TimePages::inner(float width) const {
  return std::min(width / m_scale - 2.0F * Tokens::componentPagePadding, kPageMost);
}

std::unique_ptr<Node>
TimePages::scrolled(std::unique_ptr<Flex> page, ScrollViewState& state, float width, float height) const {
  const float s = m_scale;
  const float padding = Tokens::componentPagePadding * s;
  auto scroll = ui::scrollView(
      {.state = &state,
       .contentScale = s,
       .scrollbarAutoHide = true,
       .viewportPaddingH = padding,
       .maxContentWidth = kPageMost * s,
       .viewportPaddingV = 0.0F,
       .height = height,
       .flexGrow = 1.0F}
  );
  page->setPadding(Tokens::spaceP8 * s, 0.0F, padding, 0.0F);
  page->setMinWidth(inner(width) * s); // a page with little on it is as wide as the others
  scroll->content()->addChild(std::move(page));
  return scroll;
}

std::unique_ptr<Flex>
TimePages::title(const std::string& title, const std::string& note, std::unique_ptr<Node> end) const {
  const float s = m_scale;
  auto row = ui::row({.align = FlexAlign::End, .gap = Tokens::spaceP16 * s});
  auto words = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s, .flexGrow = 1.0F});
  words->addChild(time_parts::text(title, {.size = Tokens::typeLarge.size, .weight = FontWeight::SemiBold}, s));
  if (!note.empty()) {
    words->addChild(time_parts::text(note, {.color = colorSpecFromRole(ColorRole::Label2), .lines = 2}, s));
  }
  row->addChild(std::move(words));
  row->addChild(std::move(end));
  return row;
}

void TimePages::said(Flex& row, const Field& shown) const {
  const float s = m_scale;
  if (!shown.says.empty()) {
    row.addChild(time_parts::text(shown.says, {.color = colorSpecFromRole(ColorRole::Label2)}, s));
  }
  if (shown.undo) {
    row.addChild(
        ui::button(
            {.text = tr("undo"),
             .controlHeight = Tokens::sizeControlM * s,
             .paddingH = Tokens::spaceP16 * s,
             .radius = Tokens::sizeControlM * s / 2.0F,
             .onClick = m_actions.undo,
             .configure = [](Button& button) { button.setTabStop(true); }}
        )
    );
  }
}

std::unique_ptr<Flex> TimePages::steps(const Steps& steps, const Field* shown) const {
  const float s = m_scale;
  const float side = Tokens::sizeControlM * s;
  auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
  if (shown != nullptr) {
    said(*row, *shown);
  }
  const auto arrow = [&](const char* symbol, const char* name, const std::function<void()>& onClick) {
    row->addChild(
        ui::button(
            {.glyph = std::string(symbol),
             .glyphSize = Tokens::sizeSymbol * s,
             .controlHeight = side,
             .tooltip = tr(name),
             .padding = 0.0F,
             .radius = side / 2.0F,
             .width = side,
             .height = side,
             .onClick = onClick,
             .configure = [](Button& button) { button.setTabStop(true); }}
        )
    );
  };
  arrow("chevron-left", steps.before, steps.onBefore);
  row->addChild(
      ui::button(
          {.text = steps.middle,
           .controlHeight = side,
           .paddingH = Tokens::spaceP16 * s,
           .radius = side / 2.0F,
           .onClick = steps.onMiddle,
           .configure = [](Button& button) { button.setTabStop(true); }}
      )
  );
  arrow("chevron-right", steps.after, steps.onAfter);
  return row;
}

std::unique_ptr<Flex> TimePages::closed() const {
  if (m_data.stock() == TimeData::Stock::Failed) {
    return ui::emptyState(
        {.glyph = "calendar-off", .title = tr("closed.failed"), .body = tr("closed.failed-hint"), .scale = m_scale}
    );
  }
  return ui::emptyState({.glyph = "calendar", .title = tr("closed.loading"), .body = {}, .scale = m_scale});
}

std::unique_ptr<Node>
TimePages::today(local_days day, const Field& shown, Input** input, float width, float height, float scale) {
  m_scale = scale;
  const float s = scale;
  const local_days now = dayOf({}, std::time(nullptr));
  auto page = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP24 * s});

  std::string note = m_data.nepaliDate();
  if (!m_data.weather().empty()) {
    note += (note.empty() ? "" : ". ") + m_data.weather();
  }
  note += note.empty() ? "" : ".";
  auto around = steps(
      {.before = "day-before",
       .after = "day-after",
       .middle = tr("today"),
       .onBefore = [this, day] { m_actions.show(day - days{1}); },
       .onMiddle = [this, now] { m_actions.show(now); },
       .onAfter = [this, day] { m_actions.show(day + days{1}); }},
      nullptr
  );
  page->addChild(title(dayTitle(day), note, std::move(around)));
  if (m_data.stock() != TimeData::Stock::Ready) {
    page->addChild(closed());
    return scrolled(std::move(page), m_todayScroll, width, height);
  }

  const float room = inner(width);
  page->addChild(field(shown, input));
  page->addChild(timeline(day, room));
  const bool two = room >= kTwoColumns;
  auto columns = two ? ui::row({.align = FlexAlign::Start, .gap = Tokens::spaceP32 * s})
                     : ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP24 * s});
  auto left = plans(day);
  auto right = dayAfter(day);
  if (two) {
    // The day itself gets more of the width than the one after it.
    const float second = std::floor((room - Tokens::spaceP32) * 0.44F);
    left->setMinWidth((room - Tokens::spaceP32 - second) * s);
    left->setMaxWidth((room - Tokens::spaceP32 - second) * s);
    right->setMinWidth(second * s);
    right->setMaxWidth(second * s);
  }
  columns->addChild(std::move(left));
  columns->addChild(std::move(right));
  page->addChild(std::move(columns));
  return scrolled(std::move(page), m_todayScroll, width, height);
}

std::unique_ptr<Node> TimePages::field(const Field& shown, Input** input) {
  const float s = m_scale;
  auto box = ui::row(
      {.align = FlexAlign::Center,
       .gap = Tokens::spaceP12 * s,
       .paddingH = Tokens::spaceP16 * s,
       .fill = colorSpecFromRole(ColorRole::Card),
       .radius = Style::scaledRadius(Tokens::radiusR16, s),
       .border = colorSpecFromRole(ColorRole::Stroke),
       .minHeight = 52.0F * s}
  );
  box->addChild(
      ui::glyph(
          {.glyph = std::string("plus"),
           .glyphSize = Tokens::sizeSymbolL * s,
           .color = colorSpecFromRole(ColorRole::AccentText)}
      )
  );
  box->addChild(
      ui::input(
          {.out = input,
           .value = shown.typed,
           .placeholder = tr("field.hint"),
           .fontSize = Tokens::typeTitle2.size * s,
           .controlHeight = Tokens::sizeControlL * s,
           .horizontalPadding = 0.0F,
           .frameVisible = false,
           .flexGrow = 1.0F,
           .onChange = m_actions.typed,
           .onSubmit = [this](const std::string&) { m_actions.add(); },
           .onKeyEvent = m_actions.fieldKey}
      )
  );
  (*input)->inputArea()->setTabFocusKey("time.field"); // keeps the focus while the page is built again
  auto says = time_parts::text({}, {.weight = FontWeight::Medium}, s);
  m_fieldSays = static_cast<Label*>(box->addChild(std::move(says)));
  m_fieldKey = box->addChild(ui::keycap({.text = tr("field.key"), .scale = s}));
  m_fieldUndo = box->addChild(
      ui::button(
          {.text = tr("undo"),
           .controlHeight = Tokens::sizeControlM * s,
           .onClick = m_actions.undo,
           .configure = [](Button& button) { button.setTabStop(true); }}
      )
  );
  setField(shown);
  return box;
}

void TimePages::setField(const Field& field) {
  if (m_fieldSays == nullptr) {
    return;
  }
  m_fieldSays->setText(field.says);
  m_fieldSays->setColor(colorSpecFromRole(field.good ? ColorRole::AccentText : ColorRole::Label2));
  m_fieldSays->setVisible(!field.says.empty());
  m_fieldKey->setVisible(field.says.empty() && field.typed.empty());
  m_fieldUndo->setVisible(field.undo);
}

std::unique_ptr<Node> TimePages::timeline(local_days day, float width) {
  const std::int64_t now = std::time(nullptr);
  const Span whole = dayIn({}, day);
  const bool isToday = whole.holds(now);
  const std::vector<TimeEvent> all = m_data.events(whole);
  std::vector<TimeEvent> plans;
  std::ranges::copy_if(all, std::back_inserter(plans), [](const TimeEvent& event) { return !event.allDay; });

  // Today from this hour on, at least the last six hours of it; another day
  // from seven, or its first plan.
  std::int64_t from = whole.from + 7 * kHour;
  if (isToday) {
    from = std::min(whole.from + (now - whole.from) / kHour * kHour, whole.to - 6 * kHour);
  } else if (!plans.empty()) {
    from = std::min(from, std::max(whole.from, whole.from + (plans.front().span.from - whole.from) / kHour * kHour));
  }
  const float names = width >= kTwoColumns ? kNames : kNamesNarrow;
  const TimeAxis axis{.span = {.from = from, .to = whole.to}, .x = names, .width = width - names};
  const std::vector<City>& cities = m_data.cities();
  constexpr float kTop = 26.0F;
  const float bottom = kTop + kBand + (cities.empty() ? 0.0F : 20.0F + kClock * static_cast<float>(cities.size()));

  auto node = ui::node({.width = width * m_scale, .height = bottom * m_scale});
  Sheet sheet(*node, m_scale);
  const ColorSpec second = colorSpecFromRole(ColorRole::Label2);

  // The hours
  const int every = axis.every(96.0F);
  for (std::int64_t at = axis.span.from; at <= axis.span.to; at += kHour) {
    const auto number = hourAt({}, at);
    const bool last = at == axis.span.to;
    if (!number.has_value() || *number % every != 0 || (isToday && std::abs(axis.at(at) - axis.at(now)) < 44.0F)) {
      continue;
    }
    const bool first = axis.at(at) - axis.x < 18.0F;
    sheet.text(
        axis.at(at), 9.0F, last ? "24:00" : clock({}, at), {.size = Tokens::typeFootnote.size, .color = second}, 44.0F,
        last        ? TextAlign::End
            : first ? TextAlign::Start
                    : TextAlign::Center
    );
  }

  // The day as one band
  sheet.box(axis.x, kTop, axis.width, kBand, Tokens::radiusR16, colorSpecFromRole(ColorRole::Fill1, 1.0F));
  sheet.box(axis.x, kTop, axis.width, kBand, Tokens::radiusR16, colorSpecFromRole(ColorRole::Fill1, 1.0F));
  std::vector<Span> spans;
  for (const TimeEvent& event : plans) {
    spans.push_back(event.span);
  }
  const Span rest{.from = isToday ? now : axis.span.from, .to = axis.span.to};
  const std::int64_t free = total(freeIn(spans, rest));
  sheet.text(0.0F, kTop + 26.0F, tr(isToday ? "rest" : "whole-day"), {.weight = FontWeight::SemiBold}, names - 12.0F);
  sheet.text(
      0.0F, kTop + 46.0F, i18n::tr("time.free", "length", length(free)),
      {.size = Tokens::typeFootnote.size, .color = second}, names - 12.0F
  );

  const auto next = std::ranges::find_if(plans, [&](const TimeEvent& event) { return event.span.to > now; });
  const std::vector<Row> rows = rowsOf(spans);
  float edge = axis.x; // the end of the last block, for the gap after it
  for (std::size_t i = 0; i < plans.size(); ++i) {
    const TimeEvent& event = plans[i];
    if (event.span.to <= axis.span.from) {
      continue;
    }
    const bool over = event.span.to <= now;
    const bool blue = isToday && next != plans.end() && &event == &*next;
    // Time kept free for oneself is grey, as what is over; its words tell them
    // apart.
    const bool grey = over || (!blue && event.quiet);
    const ColorSpec fill = blue ? colorSpecFromRole(ColorRole::Accent)
        : grey                  ? colorSpecFromRole(ColorRole::Fill3)
                                : ink();
    const ColorSpec words = blue ? colorSpecFromRole(ColorRole::OnAccent)
        : over                   ? second
        : grey                   ? colorSpecFromRole(ColorRole::Label1)
                                 : onInk();
    const ColorSpec faint = blue ? colorSpecFromRole(ColorRole::OnAccent, 0.84F)
        : grey                   ? second
                                 : onInk(time_parts::kSecond);
    const float x0 = std::max(axis.at(event.span.from), axis.x);
    const float x1 = std::min(axis.at(event.span.to), axis.x + axis.width);
    const float tall = kBand / static_cast<float>(rows[i].rows);
    const float y = kTop + tall * static_cast<float>(rows[i].row);
    const float block = std::max(x1 - x0, 4.0F) - 1.0F;
    const float high = tall - (rows[i].rows > 1 ? 2.0F : 0.0F);

    // How long it is free before this one, when there is room to say so.
    if (rows[i].row == 0 && edge > axis.x && x0 - edge >= 40.0F) {
      const std::string gap =
          length(static_cast<std::int64_t>(std::llround((x0 - edge) / axis.hour() * 12.0F)) * 5 * kMinute);
      if (x0 - edge >= 8.0F + 7.0F * static_cast<float>(gap.size())) {
        sheet.text(
            (x0 + edge) / 2.0F, kTop + kBand / 2.0F, gap, {.size = Tokens::typeFootnote.size, .color = second},
            x0 - edge, TextAlign::Center
        );
      }
    }
    edge = std::max(edge, x1);

    auto cell = ui::column(
        {.align = FlexAlign::Stretch,
         .gap = 0.0F,
         .fill = fill,
         .radius = std::min(Tokens::radiusR12, high / 2.0F) * m_scale,
         .clipChildren = true,
         .width = block * m_scale,
         .height = high * m_scale}
    );
    // Half an hour is narrow: smaller words with less room beside them.
    const bool narrow = block < 72.0F;
    const float side = narrow ? 6.0F : 10.0F;
    const float size = narrow ? Tokens::typeFootnote.size : Tokens::typeBody.size;
    cell->setPadding(
        (high >= 56.0F ? 9.0F : std::max((high - size * 1.3F) / 2.0F, 0.0F)) * m_scale, side * m_scale, 0.0F,
        side * m_scale
    );
    if (block >= 40.0F) {
      // A word that is wider than the block is cut at its end, not broken in
      // two.
      std::size_t longest = 0;
      for (std::size_t word = 0; word < event.title.size();) {
        const std::size_t end = std::min(event.title.find(' ', word), event.title.size());
        longest = std::max(longest, end - word);
        word = end + 1;
      }
      const bool fits = static_cast<float>(longest) * size * 0.6F <= block - 2.0F * side;
      const int lines = high >= 56.0F && fits ? 2 : 1;
      auto name = time_parts::text(
          event.title, {.size = size, .weight = FontWeight::SemiBold, .color = words, .lines = lines}, m_scale
      );
      name->setMaxWidth((block - 2.0F * side) * m_scale);
      cell->addChild(std::move(name));
      if (high >= 56.0F) {
        cell->addChild(time_parts::text(clock({}, event.span.from), {.size = size, .color = faint}, m_scale));
      }
    }
    Node& placed = sheet.add(std::move(cell), x0, y, 1);
    auto area = ui::inputArea(
        {.tooltip = event.title + "\n" + range({}, event.span), .width = placed.width(), .height = placed.height()}
    );
    area->setCursorShape(CursorShape::Pointer);
    area->setOnClick([this, event](const InputArea::PointerData&) { m_actions.edit(event); });
    area->setAccessible({.role = AccessibleRole::Button, .name = event.title + ", " + range({}, event.span)});
    area->setFrameSize(block * m_scale, high * m_scale);
    sheet.add(std::move(area), x0, y, 4);
  }

  // Everyone else's clock under it
  float y = kTop + kBand + 20.0F;
  for (const City& city : cities) {
    sheet.text(0.0F, y + 14.0F, city.name, {.weight = FontWeight::Medium}, names - 64.0F);
    sheet.text(names - 24.0F, y + 14.0F, clock(city.zone, isToday ? now : axis.span.from), {}, 44.0F, TextAlign::End);
    TimeMarks marks(
        sheet, axis, city,
        {.top = y,
         .tall = 14.0F,
         .mid = 9.0F,
         .low = 4.0F,
         .mark = 1.5F,
         .number = 11.0F,
         .step = axis.hour() >= 60.0F ? 5 * kMinute : 15 * kMinute,
         .every = axis.every(96.0F)},
        isToday ? now : 0
    );
    y += kClock;
  }

  // Now, through all of them
  if (isToday) {
    const float x = std::clamp(axis.at(now), axis.x + 1.0F, axis.x + axis.width - 1.0F);
    const float end = cities.empty() ? kTop + kBand : bottom - 8.0F;
    sheet.box(x - 1.0F, 20.0F, 2.0F, end - 20.0F, 1.0F, ink(), 2);
    const float pill = std::clamp(x, axis.x, axis.x + axis.width - 23.0F);
    sheet.box(pill - 23.0F, 0.0F, 46.0F, 20.0F, 10.0F, ink(), 2);
    sheet.text(
        pill, 10.0F, clock({}, now),
        {.size = Tokens::typeFootnote.size, .weight = FontWeight::SemiBold, .color = onInk()}, 46.0F, TextAlign::Center,
        3
    );
  }
  return node;
}

std::string TimePages::noteOf(const TimeEvent& event) const {
  if (event.allDay) {
    return event.location.empty() ? event.calendar : event.location;
  }
  if (const City* city = m_data.cityOf(event)) {
    return i18n::tr("time.for", "time", clock(city->zone, event.span.from), "name", whoOf(*city));
  }
  return event.location.empty()
      ? length(event.span.length())
      : i18n::tr("time.place-until", "place", event.location, "time", clock({}, event.span.to));
}

std::unique_ptr<Flex> TimePages::plans(local_days day) {
  const float s = m_scale;
  const std::int64_t now = std::time(nullptr);
  const Span whole = dayIn({}, day);
  const bool isToday = whole.holds(now);
  auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s});
  box->addChild(time_parts::heading(tr(isToday ? "next" : "plans"), {}, s));
  const std::vector<TimeEvent> events = m_data.events(whole);
  const auto ahead = [&](const TimeEvent& event) { return !event.allDay && event.span.to > now; };
  const auto next = isToday ? std::ranges::find_if(events, ahead) : events.end();
  if (next != events.end()) {
    const bool running = next->span.from <= now;
    const std::string when = running
        ? i18n::tr("time.until", "time", clock({}, next->span.to))
        : i18n::tr("time.in", "range", range({}, next->span), "length", length(next->span.from - now));
    box->addChild(
        time_parts::hero(
            {.symbol = next->url.empty() ? m_data.sign(next->calendar) : "video",
             .title = next->title,
             .note = when,
             .action = next->url.empty() ? std::string() : tr("join"),
             .onAction = [this, url = next->url] { m_actions.open(url); }},
            s
        )
    );
  }
  auto list = ui::column({.align = FlexAlign::Stretch});
  bool line = next == events.end();
  for (const TimeEvent& event : events) {
    if ((next != events.end() && &event == &*next) || (isToday && !event.allDay && event.span.to <= now)) {
      continue;
    }
    list->addChild(
        time_parts::row(
            {.time = event.allDay ? tr("all-day-short") : clock({}, event.span.from),
             .symbol = m_data.sign(event.calendar),
             .title = event.title,
             .note = noteOf(event),
             .onClick = [this, event] { m_actions.edit(event); }},
            std::exchange(line, true), s
        )
    );
  }
  if (list->children().empty() && next == events.end()) {
    list->addChild(time_parts::line(s));
    auto nothing = ui::row({.paddingV = Tokens::spaceP12 * s});
    nothing->addChild(
        time_parts::text(tr(isToday ? "nothing-more" : "nothing"), {.color = colorSpecFromRole(ColorRole::Label2)}, s)
    );
    list->addChild(std::move(nothing));
  }
  box->addChild(std::move(list));
  return box;
}

std::unique_ptr<Flex> TimePages::dayAfter(local_days day) {
  const float s = m_scale;
  const local_days after = day + days{1};
  const Span whole = dayIn({}, after);
  const std::vector<TimeEvent> events = m_data.events(whole);
  std::vector<Span> busy;
  for (const TimeEvent& event : events) {
    if (!event.allDay) {
      busy.push_back(event.span);
    }
  }
  // The longest free stretch of the working part of the day.
  const std::vector<Span> free = freeIn(busy, {.from = whole.from + 8 * kHour, .to = whole.from + 20 * kHour});
  const auto longest = std::ranges::max_element(free, {}, &Span::length);
  const std::string note = busy.empty()                     ? tr("free-all-day")
      : longest != free.end() && longest->length() >= kHour ? i18n::tr("time.free-at", "range", range({}, *longest))
                                                            : std::string();

  const bool tomorrow = day == dayOf({}, std::time(nullptr));
  auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s});
  box->addChild(time_parts::heading(tomorrow ? tr("tomorrow") : dayTitle(after), note, s));
  auto list = ui::column({.align = FlexAlign::Stretch});
  for (const TimeEvent& event : events) {
    list->addChild(
        time_parts::row(
            {.time = event.allDay ? tr("all-day-short") : clock({}, event.span.from),
             .symbol = m_data.sign(event.calendar),
             .title = event.title,
             .note = noteOf(event),
             .onClick = [this, event] { m_actions.edit(event); }},
            true, s
        )
    );
  }
  if (events.empty()) {
    list->addChild(time_parts::line(s));
    auto nothing = ui::row({.paddingV = Tokens::spaceP12 * s});
    nothing->addChild(time_parts::text(tr("nothing"), {.color = colorSpecFromRole(ColorRole::Label2)}, s));
    list->addChild(std::move(nothing));
  }
  box->addChild(std::move(list));
  return box;
}
