#include "time_sidebar.h"

#include "core/input/key_modifiers.h"
#include "core/input/key_symbols.h"
#include "platform/input_events.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "time_parts.h"
#include "time_words.h"
#include "ui/builders.h"
#include "ui/controls/selection_list.h"
#include "ui/controls/status_row.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <memory>
#include <utility>

using std::chrono::days;
using std::chrono::local_days;
using time_words::tr;

TimeSidebar::TimeSidebar(float scale, float width, float height, Props props) : m_props(std::move(props)) {
  setDirection(FlexDirection::Vertical);
  setAlign(FlexAlign::Stretch);
  setPadding(Tokens::componentSidebarPadding * scale);
  setMinHeight(height);

  auto focus = std::make_unique<InputArea>();
  focus->setParticipatesInLayout(false);
  focus->setZIndex(-1);
  focus->setFocusable(true);
  focus->setTabFocusKey("time.sidebar");
  focus->setOnFocusGain([this] { placeRing(); });
  focus->setOnFocusLoss([this] { placeRing(); });
  focus->setOnFocusVisibleChange([this] { placeRing(); });
  focus->setAccessible({.role = AccessibleRole::List, .name = tr("sidebar.name")});
  m_focus = static_cast<InputArea*>(addChild(std::move(focus)));

  const bool rail = width < Tokens::componentSidebarWidth * scale / 2.0F;
  auto list = std::make_unique<SelectionList>(scale);
  list->setGap(Tokens::spaceP2 * scale);
  // Blue is for what to act on; the page that shows is grey.
  list->setTint(colorSpecFromRole(ColorRole::Fill3));
  for (const Entry& entry : m_props.pages) {
    auto row = std::make_unique<StatusRow>(scale);
    row->setOneLine(true);
    row->setMinHeight(Tokens::componentSidebarRow * scale);
    row->setPadding(0.0F, Tokens::componentSidebarRowInset * scale);
    row->setRadius(Style::scaledRadius(Tokens::componentSidebarRowRadius, scale));
    row->setRail(rail);
    row->setOnClick([this, id = entry.id] { m_props.onPage(id); });
    row->setData(
        {.symbol = entry.symbol, .name = entry.name, .time = entry.count, .selected = entry.id == m_props.selected}
    );
    m_rows.push_back(row.get());
    list->addChild(std::move(row));
  }
  m_list = static_cast<SelectionList*>(addChild(std::move(list)));
  m_list->setSelected(selectedRow(), false);
  if (rail) {
    return;
  }
  addCalendars(scale);
  // The month needs this much under the lists.
  const float lists = (static_cast<float>(m_props.pages.size() + m_props.calendars.size()) * 34.0F + 60.0F) * scale;
  if (height - lists > 236.0F * scale) {
    addChild(ui::spacer());
    addMonth(scale, width);
  }
}

void TimeSidebar::addCalendars(float scale) {
  if (m_props.calendars.empty()) {
    return;
  }
  auto title = ui::column({.align = FlexAlign::Stretch});
  title->setPadding(
      Tokens::componentSidebarGroupTop * scale, 0.0F, Tokens::componentSidebarGroupBottom * scale,
      Tokens::componentSidebarRowInset * scale
  );
  title->addChild(
      time_parts::text(
          tr("calendars"),
          {.size = Tokens::typeFootnote.size,
           .weight = FontWeight::SemiBold,
           .color = colorSpecFromRole(ColorRole::Label2)},
          scale
      )
  );
  addChild(std::move(title));
  auto list = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP2 * scale});
  for (const Calendar& calendar : m_props.calendars) {
    auto row = std::make_unique<StatusRow>(scale);
    row->setOneLine(true);
    row->setMinHeight(Tokens::componentSidebarRow * scale);
    row->setPadding(0.0F, Tokens::componentSidebarRowInset * scale);
    row->setRadius(Style::scaledRadius(Tokens::componentSidebarRowRadius, scale));
    row->setData(
        {.symbol = calendar.hidden ? "eye-off" : calendar.symbol, .name = calendar.name, .time = calendar.note}
    );
    row->setTooltipDetail(tr(calendar.hidden ? "calendar.show" : "calendar.hide"));
    row->setOpacity(calendar.hidden ? 0.56F : 1.0F);
    row->setOnClick([this, name = calendar.name] { m_props.onCalendar(name); });
    row->setOnSecondaryClick([this, name = calendar.name](float x, float y) { m_props.onCalendarMenu(name, x, y); });
    list->addChild(std::move(row));
  }
  addChild(std::move(list));
}

void TimeSidebar::addMonth(float scale, float width) {
  const float s = scale;
  auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP4 * s, .paddingH = Tokens::spaceP4 * s});
  auto head = ui::row({.align = FlexAlign::Center});
  head->setPadding(0.0F, 0.0F, 0.0F, Tokens::spaceP4 * s);
  auto name = time_parts::text(time_words::monthTitle(m_props.month), {.weight = FontWeight::SemiBold}, s);
  name->setFlexGrow(1.0F);
  head->addChild(std::move(name));
  const auto step = [&](const char* symbol, const char* tooltip, std::chrono::months by) {
    const float side = Tokens::sizeControlS * s;
    head->addChild(
        ui::button(
            {.glyph = std::string(symbol),
             .glyphSize = 14.0F * s,
             .controlHeight = side,
             .variant = ButtonVariant::Ghost,
             .tooltip = tr(tooltip),
             .padding = 0.0F,
             .width = side,
             .height = side,
             .onClick = [this, to = m_props.month + by] { m_props.onMonth(to); }}
        )
    );
  };
  step("chevron-left", "month-before", std::chrono::months{-1});
  step("chevron-right", "month-after", std::chrono::months{1});
  box->addChild(std::move(head));

  const float cell = std::floor((width - 2.0F * (Tokens::componentSidebarPadding + Tokens::spaceP4) * s) / 7.0F);
  const float high = Tokens::sizeControlS * s;
  auto letters = ui::row({.align = FlexAlign::Center});
  for (int i = 0; i < 7; ++i) {
    auto letter = time_parts::text(
        tr("day-letter." + std::to_string((m_props.firstWeekday + i) % 7)),
        {.size = Tokens::typeCaption.size, .color = colorSpecFromRole(ColorRole::Label2)}, s
    );
    letter->setMinWidth(cell);
    letter->setTextAlign(TextAlign::Center);
    letters->addChild(std::move(letter));
  }
  box->addChild(std::move(letters));

  const local_days first{m_props.month / std::chrono::day{1}};
  const int before = (static_cast<int>(std::chrono::weekday{first}.c_encoding()) - m_props.firstWeekday + 7) % 7;
  auto weeks = ui::column({.align = FlexAlign::Stretch});
  for (int week = 0; week < 6; ++week) {
    const local_days monday = first + days{week * 7 - before};
    const std::chrono::year_month_day start{monday};
    if (week > 0 && start.year() / start.month() != m_props.month) {
      break; // a week of the next month alone
    }
    auto row = ui::row({.align = FlexAlign::Center});
    for (int i = 0; i < 7; ++i) {
      const local_days day = monday + days{i};
      const std::chrono::year_month_day date{day};
      const bool here = date.year() / date.month() == m_props.month;
      const bool today = day == m_props.today;
      const bool chosen = day == m_props.day && !today;
      auto hit = ui::row(
          {.align = FlexAlign::Center,
           .justify = FlexJustify::Center,
           .width = cell,
           .height = high,
           .onClick = [this, day] { m_props.onDay(day); }}
      );
      auto disc = ui::row(
          {.align = FlexAlign::Center,
           .justify = FlexJustify::Center,
           .fill = today ? time_parts::ink()
               : chosen  ? colorSpecFromRole(ColorRole::Fill3)
                         : clearColorSpec(),
           .radius = 11.0F * s,
           .width = 22.0F * s,
           .height = 22.0F * s}
      );
      disc->addChild(
          time_parts::text(
              std::to_string(static_cast<unsigned>(date.day())),
              {.size = Tokens::typeCaption.size,
               .weight = today || chosen ? FontWeight::SemiBold : FontWeight::Medium,
               .color = today ? time_parts::onInk() : colorSpecFromRole(here ? ColorRole::Label1 : ColorRole::Label3)},
              s
          )
      );
      hit->addChild(std::move(disc));
      row->addChild(std::move(hit));
    }
    weeks->addChild(std::move(row));
  }
  box->addChild(std::move(weeks));
  addChild(std::move(box));
}

StatusRow* TimeSidebar::selectedRow() const {
  const auto it = std::ranges::find(m_props.pages, m_props.selected, &Entry::id);
  return it != m_props.pages.end() ? m_rows[static_cast<std::size_t>(it - m_props.pages.begin())] : nullptr;
}

bool TimeSidebar::onKey(const KeyboardEvent& event) {
  constexpr std::uint32_t kChord = KeyMod::Shift | KeyMod::Ctrl | KeyMod::Alt | KeyMod::Super;
  if (!event.pressed || (event.modifiers & kChord) != 0 || m_props.pages.empty()) {
    return false;
  }
  const auto it = std::ranges::find(m_props.pages, m_props.selected, &Entry::id);
  const auto last = std::prev(m_props.pages.end());
  auto next = it;
  if (KeySymbol::isUp(event.sym)) {
    next = it == m_props.pages.begin() || it == m_props.pages.end() ? m_props.pages.begin() : std::prev(it);
  } else if (KeySymbol::isDown(event.sym)) {
    next = it == m_props.pages.end() || it == last ? last : std::next(it);
  } else {
    return false;
  }
  if (next != it) {
    m_props.onPage(next->id);
  }
  return true;
}

void TimeSidebar::doLayout(Renderer& renderer) {
  Flex::doLayout(renderer);
  placeRing();
}

void TimeSidebar::doArrange(Renderer& renderer, const LayoutRect& rect) {
  Flex::doArrange(renderer, rect);
  placeRing();
}

void TimeSidebar::placeRing() {
  m_focus->setPosition(m_list->x(), m_list->y());
  m_focus->setFrameSize(m_list->width(), m_list->height());
  const StatusRow* row = selectedRow();
  FocusRing::Shape shape;
  if (row != nullptr) {
    shape = {
        .x = m_list->x() + row->x(),
        .y = m_list->y() + row->y(),
        .width = row->width(),
        .height = row->height(),
        .radius = row->radius()
    };
  }
  m_ring.sync(*this, row != nullptr && FocusRing::wanted(m_focus), shape);
}
