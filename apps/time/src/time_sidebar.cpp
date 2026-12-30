#include "time_sidebar.h"

#include "core/input/key_modifiers.h"
#include "core/input/key_symbols.h"
#include "platform/input_events.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "time_parts.h"
#include "time_words.h"
#include "tokens/sidebar.h"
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
  const float inner = width / scale - 2.0F * (Tokens::componentSidebarPadding + Tokens::spaceP4);
  auto month = time_parts::smallMonth(
      {.month = m_props.month,
       .today = m_props.today,
       .day = m_props.day,
       .firstWeekday = m_props.firstWeekday,
       .cell = std::floor(inner / 7.0F),
       .onDay = m_props.onDay,
       .onMonth = m_props.onMonth},
      scale
  );
  month->setPadding(0.0F, Tokens::spaceP4 * scale);
  addChild(std::move(month));
}

void TimeSidebar::setCount(const std::string& page, const std::string& count) {
  const auto it = std::ranges::find(m_props.pages, page, &Entry::id);
  if (it != m_props.pages.end() && it->count != count) {
    it->count = count;
    m_rows[static_cast<std::size_t>(it - m_props.pages.begin())]->setTime(count);
  }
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
