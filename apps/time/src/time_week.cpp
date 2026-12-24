#include "core/input/key_symbols.h"
#include "i18n/i18n.h"
#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "time_pages.h"
#include "time_parts.h"
#include "time_words.h"
#include "ui/builders.h"
#include "ui/controls/focus_ring.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <ctime>
#include <format>
#include <utility>

using namespace time_rules;
using namespace time_words;
using std::chrono::days;
using std::chrono::floor;
using std::chrono::local_days;
using std::chrono::minutes;
using time_parts::ink;
using time_parts::onInk;
using time_parts::Sheet;

namespace {

  constexpr float kHourHeight = 48.0F;
  constexpr float kGutter = 52.0F;
  constexpr float kCityFrom = 760.0F; // the page is wide enough for a second clock
  constexpr float kTop = 8.0F;        // over midnight, for half of its number
  constexpr float kLane = 24.0F;
  constexpr int kDay = 24 * 60;
  constexpr int kStep = 15;

  // Where the days stand.
  struct Columns {
    local_days first;
    float x = 0.0F;
    float day = 0.0F; // the width of one

    [[nodiscard]] float at(int column) const noexcept { return x + day * static_cast<float>(column); }
  };

  struct Look {
    ColorSpec fill;
    ColorSpec words;
    ColorSpec second;
  };

  // Black is ahead, blue the next one, grey what is over and time for oneself.
  Look lookOf(const TimeEvent& event, bool next, std::int64_t now) {
    if (next) {
      return {
          colorSpecFromRole(ColorRole::Accent), colorSpecFromRole(ColorRole::OnAccent),
          colorSpecFromRole(ColorRole::OnAccent, 0.84F)
      };
    }
    if (event.span.to <= now) {
      return {
          time_parts::covering(ColorRole::Fill1), colorSpecFromRole(ColorRole::Label2),
          colorSpecFromRole(ColorRole::Label2)
      };
    }
    if (event.quiet) {
      return {
          time_parts::covering(ColorRole::Fill3), colorSpecFromRole(ColorRole::Label1),
          colorSpecFromRole(ColorRole::Label2)
      };
    }
    return {ink(), onInk(), onInk(time_parts::kSecond)};
  }

  // The hours of the seven days. A drag on the free part makes an event, one on an event moves it, and one on its lower
  // edge makes it longer; all of them only move an outline until the button comes up.
  class WeekGrid final : public Node {
  public:
    struct Props {
      Columns columns;
      std::vector<TimeEvent> events;
      const City* city = nullptr; // whose clock is beside the user's
      std::int64_t now = 0;
      float width = 0.0F; // logical px
      float scale = 1.0F;
      std::function<void(const TimeEvent& event)> onEdit;
      std::function<void(Span span)> onCreate;
      std::function<void(const TimeEvent& event, Span span)> onMove;
      std::function<void(const TimeEvent& event)> onRemove;
      std::function<void(bool busy)> onBusy;
      std::function<void()> onChanged;
    };

    explicit WeekGrid(Props props) : m_props(std::move(props)), m_sheet(*this, m_props.scale) {
      setSize(m_props.width * m_props.scale, kHeight * m_props.scale);
      lines();
      free();
      for (int column = 0; column < 7; ++column) {
        day(column);
      }
      nowLine();
      auto ghost = ui::box(
          {.fill = colorSpecFromRole(ColorRole::Accent, 0.16F),
           .radius = Style::scaledRadius(Tokens::radiusR8, scale())}
      );
      ghost->setBorder(colorSpecFromRole(ColorRole::Accent), 2.0F * scale());
      ghost->setVisible(false);
      m_ghost = static_cast<Box*>(&m_sheet.add(std::move(ghost), 0.0F, 0.0F, 6));
      m_ghostTime = &m_sheet.text(
          0.0F, 0.0F, {},
          {.size = Tokens::typeCaption.size,
           .weight = FontWeight::SemiBold,
           .color = colorSpecFromRole(ColorRole::AccentText)},
          std::max(m_props.columns.day - 14.0F, 10.0F), TextAlign::Start, 7
      );
      m_ghostTime->setVisible(false);
    }

    static constexpr float kHeight = kTop + 24.0F * kHourHeight + 12.0F;
    [[nodiscard]] static float yOf(int minute) noexcept {
      return kTop + static_cast<float>(minute) / 60.0F * kHourHeight;
    }

  protected:
    void doLayout(Renderer& renderer) override {
      Node::doLayout(renderer);
      placeRing();
    }

  private:
    // A day and the minutes on its clock.
    struct Slot {
      int column = 0;
      int minute = 0;
    };
    struct Drag {
      enum class Kind : std::uint8_t { None, Create, Move, Resize };
      Kind kind = Kind::None;
      const TimeEvent* event = nullptr;
      Slot from;
      bool moved = false;
      Span span;
    };

    [[nodiscard]] float scale() const noexcept { return m_props.scale; }

    void lines() {
      const ColorSpec line = colorSpecFromRole(ColorRole::Separator);
      const ColorSpec second = colorSpecFromRole(ColorRole::Label2);
      const Columns& columns = m_props.columns;
      const Span first = dayIn({}, columns.first);
      for (int hour = 0; hour <= 24; ++hour) {
        const float y = yOf(hour * 60);
        m_sheet.box(columns.x, y, m_props.width - columns.x, 1.0F, 0.0F, line);
        if (hour == 24) {
          break;
        }
        const time_parts::Text style{.size = Tokens::typeCaption.size, .color = second};
        m_sheet.text(columns.x - 10.0F, y, std::format("{:02}:00", hour), style, 40.0F, TextAlign::End);
        if (m_props.city != nullptr) {
          m_sheet.text(
              columns.x - kGutter - 10.0F, y, clock(m_props.city->zone, first.from + hour * kHour), style, 40.0F,
              TextAlign::End
          );
        }
      }
      for (int column = 1; column < 7; ++column) {
        m_sheet.box(columns.at(column), yOf(0), 1.0F, 24.0F * kHourHeight, 0.0F, line);
      }
    }

    // The part that no event is on.
    void free() {
      auto area = ui::inputArea({.cursorShape = CursorShape::Default});
      area->setFrameSize((m_props.width - m_props.columns.x) * scale(), 24.0F * kHourHeight * scale());
      InputArea* const raw = area.get();
      area->setOnPress([this, raw](const InputArea::PointerData& data) {
        const Slot slot = slotAt(*raw, data);
        if (data.pressed) {
          begin(Drag::Kind::Create, nullptr, slot);
          // Pressed where it will be: the half hour under the pointer, for an hour.
          m_drag.from.minute = std::min(slot.minute / 30 * 30, kDay - 60);
          m_drag.span = span(m_drag.from.column, m_drag.from.minute, 60);
          show();
        } else if (m_drag.kind == Drag::Kind::Create) {
          const Span made = m_drag.span;
          end(true);
          m_props.onCreate(made);
        }
      });
      area->setOnMotion([this, raw](const InputArea::PointerData& data) {
        if (!raw->pressed() || m_drag.kind != Drag::Kind::Create) {
          return;
        }
        const int to = snapped(slotAt(*raw, data).minute);
        if (std::abs(to - m_drag.from.minute) < kStep && !m_drag.moved) {
          return;
        }
        m_drag.moved = true;
        const int from = std::min(m_drag.from.minute, to);
        m_drag.span = span(m_drag.from.column, from, std::max(std::abs(to - m_drag.from.minute), kStep));
        show();
      });
      area->setOnCancel([this] { end(false); });
      m_sheet.add(std::move(area), m_props.columns.x, yOf(0), 1);
    }

    void day(int column) {
      const local_days today = m_props.columns.first + days{column};
      const Span whole = dayIn({}, today);
      std::vector<const TimeEvent*> events;
      std::vector<Span> spans;
      for (const TimeEvent& event : m_props.events) {
        if (event.span.from < whole.to && (event.span.to > whole.from || event.span.from >= whole.from)) {
          events.push_back(&event);
          // What is drawn is at least this long, so that a short one has room for its name.
          spans.push_back({.from = event.span.from, .to = std::max(event.span.to, event.span.from + 25 * kMinute)});
        }
      }
      const std::vector<Row> rows = rowsOf(spans);
      for (std::size_t i = 0; i < events.size(); ++i) {
        const TimeEvent& event = *events[i];
        const int from = minuteOf(std::max(event.span.from, whole.from), today);
        const int to = spans[i].to >= whole.to ? kDay : minuteOf(spans[i].to, today);
        const float wide = (m_props.columns.day - 4.0F) / static_cast<float>(rows[i].rows);
        block(
            event, m_props.columns.at(column) + 3.0F + wide * static_cast<float>(rows[i].row), yOf(from) + 1.0F,
            wide - (rows[i].rows > 1 ? 2.0F : 0.0F) - 1.0F, yOf(to) - yOf(from) - 2.0F, event.span.from >= whole.from
        );
      }
    }

    void block(const TimeEvent& event, float x, float y, float width, float height, bool first) {
      const float s = scale();
      const bool next = &event == m_next || (m_next == nullptr && nextIs(event));
      const Look look = lookOf(event, next, m_props.now);
      auto cell = ui::column(
          {.align = FlexAlign::Stretch,
           .fill = look.fill,
           .radius = Style::scaledRadius(Tokens::radiusR8, s),
           .clipChildren = true,
           .width = width * s,
           .height = height * s}
      );
      const float side = width >= 72.0F ? 8.0F : 5.0F;
      const float size = Tokens::typeFootnote.size;
      const float high = std::round(size * 1.4F);
      const bool two = height >= 2.0F * high + 6.0F;
      cell->setPadding((two ? 5.0F : std::max((height - high) / 2.0F, 0.0F)) * s, side * s, 0.0F, side * s);
      if (width >= 26.0F && first) {
        auto name = time_parts::text(
            event.title,
            {.size = size,
             .weight = FontWeight::SemiBold,
             .color = look.words,
             .lines = height >= 3.0F * high + 8.0F && event.title.contains(' ') && width >= 72.0F ? 2 : 1},
            s
        );
        name->setMaxWidth((width - 2.0F * side) * s);
        cell->addChild(std::move(name));
        if (two) {
          auto time = time_parts::text(
              width >= 92.0F ? range({}, event.span) : clock({}, event.span.from), {.size = size, .color = look.second},
              s
          );
          time->setMaxWidth((width - 2.0F * side) * s);
          cell->addChild(std::move(time));
        }
      }
      m_sheet.add(std::move(cell), x, y, 2);

      auto area = ui::inputArea(
          {.cursorShape = CursorShape::Pointer,
           .focusable = true,
           .tabStop = first,
           .tooltip = event.title + "\n" + range({}, event.span)}
      );
      InputArea* const raw = area.get();
      area->setTabFocusKey("week." + event.id + std::to_string(event.span.from));
      area->setFrameSize(width * s, height * s);
      area->setAccessible(
          {.role = AccessibleRole::Button,
           .name = event.title + ", " + dayTitle(dayOf({}, event.span.from)) + ", " + range({}, event.span)}
      );
      area->setOnClick([this, &event](const InputArea::PointerData&) {
        if (!std::exchange(m_dragged, false)) {
          m_props.onEdit(event);
        }
      });
      area->setOnFocusGain([this, raw] {
        m_focused = raw;
        placeRing();
      });
      area->setOnFocusLoss([this, raw] {
        if (m_focused == raw) {
          m_focused = nullptr;
        }
        placeRing();
      });
      area->setOnFocusVisibleChange([this] { placeRing(); });
      if (event.editable) {
        area->setOnKeyDown([this, &event](const InputArea::KeyData& key) {
          if (key.pressed && KeySymbol::isDelete(key.sym)) {
            m_props.onRemove(event);
          }
        });
        grab(*area, Drag::Kind::Move, event);
      }
      m_sheet.add(std::move(area), x, y, 4);

      if (event.editable && height >= 20.0F) {
        auto edge = ui::inputArea({.cursorShape = CursorShape::NsResize});
        edge->setFrameSize(width * s, 7.0F * s);
        grab(*edge, Drag::Kind::Resize, event);
        m_sheet.add(std::move(edge), x, y + height - 6.0F, 5);
      }
    }

    void grab(InputArea& area, Drag::Kind kind, const TimeEvent& event) {
      area.setOnPress([this, raw = &area, kind, &event](const InputArea::PointerData& data) {
        if (data.pressed) {
          m_dragged = false;
          begin(kind, &event, slotAt(*raw, data));
          return;
        }
        if (m_drag.event != &event) {
          return;
        }
        const Drag done = m_drag;
        end(done.moved);
        if (done.moved) {
          m_props.onMove(event, done.span);
        }
      });
      area.setOnMotion([this, raw = &area, kind, &event](const InputArea::PointerData& data) {
        if (!raw->pressed() || m_drag.event != &event) {
          return;
        }
        const Slot slot = slotAt(*raw, data);
        const local_days day = dayOf({}, event.span.from);
        const int start = minuteOf(event.span.from, day);
        const int length = static_cast<int>(event.span.length() / kMinute);
        if (!m_drag.moved && slot.column == m_drag.from.column && std::abs(slot.minute - m_drag.from.minute) < 8) {
          return; // not yet a drag
        }
        m_drag.moved = true;
        m_dragged = true;
        if (kind == Drag::Kind::Resize) {
          const int to = std::max(snapped(start + length + slot.minute - m_drag.from.minute), start + kStep);
          m_drag.span = {.from = event.span.from, .to = instant({}, day + minutes{to})};
        } else {
          const int from = std::clamp(snapped(start + slot.minute - m_drag.from.minute), 0, kDay - kStep);
          const local_days to = day + days{slot.column - m_drag.from.column};
          const std::int64_t at = instant({}, to + minutes{from});
          m_drag.span = {.from = at, .to = at + event.span.length()};
        }
        show();
      });
      area.setOnCancel([this] { end(false); });
    }

    void begin(Drag::Kind kind, const TimeEvent* event, Slot from) {
      m_drag = {.kind = kind, .event = event, .from = from};
      m_props.onBusy(true);
    }

    // `keep`: the outline stays until the page is built again with the event.
    void end(bool keep) {
      m_drag = {};
      if (!keep) {
        m_ghost->setVisible(false);
        m_ghostTime->setVisible(false);
        m_props.onChanged();
      }
      m_props.onBusy(false);
    }

    void show() {
      const float s = scale();
      const local_days day = dayOf({}, m_drag.span.from);
      const int column = static_cast<int>((day - m_props.columns.first).count());
      const int from = minuteOf(m_drag.span.from, day);
      const int to = std::min(from + static_cast<int>(m_drag.span.length() / kMinute), kDay);
      const bool here = column >= 0 && column < 7;
      const float x = m_props.columns.at(std::clamp(column, 0, 6)) + 3.0F;
      const float y = yOf(from) + 1.0F;
      m_ghost->setVisible(here);
      m_ghost->setPosition(std::round(x * s), std::round(y * s));
      m_ghost->setSize((m_props.columns.day - 5.0F) * s, (yOf(to) - yOf(from) - 2.0F) * s);
      m_ghostTime->setVisible(here);
      m_ghostTime->setText(range({}, m_drag.span));
      m_ghostTime->setPosition(std::round((x + 8.0F) * s), std::round((y + 4.0F) * s));
      m_props.onChanged();
    }

    void nowLine() {
      const local_days today = dayOf({}, m_props.now);
      const auto column = (today - m_props.columns.first).count();
      if (column < 0 || column > 6) {
        return;
      }
      const float x = m_props.columns.at(static_cast<int>(column));
      const float y = yOf(minuteOf(m_props.now, today));
      m_sheet.box(x, y - 1.0F, m_props.columns.day, 2.0F, 1.0F, ink(), 3);
      m_sheet.box(x - 4.0F, y - 4.0F, 8.0F, 8.0F, 4.0F, ink(), 3);
    }

    [[nodiscard]] bool nextIs(const TimeEvent& event) {
      if (m_next == nullptr) {
        const auto next =
            std::ranges::find_if(m_props.events, [&](const TimeEvent& other) { return other.span.to > m_props.now; });
        // Blue is for today alone: next week has nothing to act on yet.
        if (next != m_props.events.end() && dayOf({}, next->span.from) <= dayOf({}, m_props.now)) {
          m_next = &*next;
        }
      }
      return &event == m_next;
    }

    [[nodiscard]] Slot slotAt(const InputArea& area, const InputArea::PointerData& data) const {
      const float x = (area.x() + data.localX) / scale();
      const float y = (area.y() + data.localY) / scale();
      return {
          .column = std::clamp(static_cast<int>(std::floor((x - m_props.columns.x) / m_props.columns.day)), 0, 6),
          .minute = std::clamp(static_cast<int>((y - kTop) / kHourHeight * 60.0F), 0, kDay)
      };
    }
    [[nodiscard]] Span span(int column, int from, int length) const {
      const local_days day = m_props.columns.first + days{column};
      return {.from = instant({}, day + minutes{from}), .to = instant({}, day + minutes{from + length})};
    }
    [[nodiscard]] static int snapped(int minute) noexcept { return (minute + kStep / 2) / kStep * kStep; }
    [[nodiscard]] static int minuteOf(std::int64_t at, local_days day) {
      return static_cast<int>(std::chrono::duration_cast<minutes>(localTime({}, at) - day).count());
    }

    void placeRing() {
      const bool on = m_focused != nullptr && FocusRing::wanted(m_focused);
      FocusRing::Shape shape;
      if (on) {
        shape = {
            .x = m_focused->x(),
            .y = m_focused->y(),
            .width = m_focused->width(),
            .height = m_focused->height(),
            .radius = Style::scaledRadius(Tokens::radiusR8, scale())
        };
      }
      m_ring.sync(*this, on, shape);
    }

    Props m_props;
    Sheet m_sheet;
    Drag m_drag;
    bool m_dragged = false; // the click at the end of a drag is not one
    const TimeEvent* m_next = nullptr;
    Box* m_ghost = nullptr;
    Label* m_ghostTime = nullptr;
    InputArea* m_focused = nullptr;
    FocusRing m_ring;
  };

} // namespace

std::unique_ptr<Node>
TimePages::week(local_days day, const Field& shown, int firstWeekday, float width, float height, float scale) {
  m_scale = scale;
  const float s = scale;
  const std::int64_t now = std::time(nullptr);
  const local_days today = dayOf({}, now);
  const local_days first = weekStart(day, firstWeekday);
  const local_days last = first + days{6};
  const float padding = Tokens::componentPagePadding;
  const float room = width / s - 2.0F * padding;

  // "Week 52, Poush 5 to 11, 2083"
  std::string note = i18n::tr("time.week.number", "number", weekNumber(first));
  if (const auto from = m_data.nepali(first), to = m_data.nepali(last); from.has_value() && to.has_value()) {
    note += from->month == to->month
        ? std::format(
              ", {} {}, {}", m_data.nepaliMonth(from->month), i18n::tr("time.range", "from", from->day, "to", to->day),
              from->year
          )
        : std::format(
              ", {}, {}",
              i18n::tr(
                  "time.range", "from", std::format("{} {}", m_data.nepaliMonth(from->month), from->day), "to",
                  std::format("{} {}", m_data.nepaliMonth(to->month), to->day)
              ),
              to->year
          );
  }
  note += ".";
  if (first > today + days{364} || last < today - days{364}) {
    note += " " + tr("outside");
  }

  auto page = ui::column({.align = FlexAlign::Stretch, .paddingH = padding * s, .height = height});
  page->setPadding(Tokens::spaceP8 * s, padding * s, 0.0F, padding * s);
  // The month that most of the week is in.
  const std::chrono::year_month_day middle{first + days{3}};
  auto top = title(
      monthAndYear(middle.year() / middle.month()), note,
      steps(
          {.before = "week.before",
           .after = "week.after",
           .middle = tr("week.this"),
           .onBefore = [this, day] { m_actions.week(day - days{7}); },
           .onMiddle = [this, today] { m_actions.week(today); },
           .onAfter = [this, day] { m_actions.week(day + days{7}); }},
          &shown
      )
  );
  top->setPadding(0.0F, 0.0F, Tokens::spaceP12 * s, 0.0F);
  page->addChild(std::move(top));
  if (m_data.stock() != TimeData::Stock::Ready) {
    page->setGap(Tokens::spaceP24 * s);
    page->addChild(closed());
    return page;
  }

  const City* city = m_data.cities().empty() || room < kCityFrom ? nullptr : &m_data.cities().front();
  const float x = kGutter + (city != nullptr ? kGutter : 0.0F);
  const Columns columns{.first = first, .x = x, .day = std::floor((room - x) / 7.0F)};
  const Span whole{.from = dayIn({}, first).from, .to = dayIn({}, last).to};

  // Bars for whole days; the others are on the hours.
  std::vector<TimeEvent> bars;
  std::vector<TimeEvent> timed;
  for (const TimeEvent& event : m_data.events(whole)) {
    (event.allDay || event.span.length() >= 24 * kHour ? bars : timed).push_back(event);
  }
  std::vector<Days> covers;
  covers.reserve(bars.size());
  for (const TimeEvent& event : bars) {
    covers.push_back(
        {.first = std::max(static_cast<int>((dayOf({}, event.span.from) - first).count()), 0),
         .last =
             std::min(static_cast<int>((dayOf({}, std::max(event.span.to - 1, event.span.from)) - first).count()), 6)}
    );
  }
  const std::vector<std::size_t> lanes = lanesOf(covers);
  constexpr std::size_t kMostLanes = 3;
  const std::size_t rows = lanes.empty() ? 0 : std::min(*std::ranges::max_element(lanes) + 1, kMostLanes);

  // The days, which stay while the hours scroll
  constexpr float kNames = 44.0F;
  const float high = kNames + (rows > 0 ? static_cast<float>(rows) * kLane + 6.0F : 0.0F);
  auto head = ui::node({.width = room * s, .height = high * s});
  Sheet sheet(*head, s);
  const ColorSpec second = colorSpecFromRole(ColorRole::Label2);
  if (city != nullptr) {
    const time_parts::Text style{.size = Tokens::typeCaption.size, .color = second};
    sheet.text(x - kGutter - 10.0F, kNames / 2.0F, city->name, style, 50.0F, TextAlign::End);
    sheet.text(x - 10.0F, kNames / 2.0F, tr("you"), style, 40.0F, TextAlign::End);
  }
  for (int i = 0; i < 7; ++i) {
    const local_days date = first + days{i};
    const float left = columns.at(i) + 8.0F;
    const auto number = std::to_string(static_cast<unsigned>(std::chrono::year_month_day{date}.day()));
    const bool isToday = date == today;
    if (isToday) {
      sheet.box(left - 3.0F, kNames / 2.0F - 14.0F, 28.0F, 28.0F, 14.0F, ink());
    }
    sheet.text(
        left + 11.0F, kNames / 2.0F, number,
        {.size = Tokens::typeTitle3.size,
         .weight = FontWeight::SemiBold,
         .color = isToday ? onInk() : colorSpecFromRole(ColorRole::Label1)},
        28.0F, TextAlign::Center, 1
    );
    const auto nepali = m_data.nepali(date);
    if (columns.day >= 66.0F) {
      sheet.text(
          left + 31.0F, kNames / 2.0F, tr(std::format("day-short.{}", std::chrono::weekday{date}.c_encoding())),
          {.weight = isToday ? FontWeight::SemiBold : FontWeight::Normal,
           .color = isToday ? colorSpecFromRole(ColorRole::Label1) : second},
          32.0F
      );
    }
    if (nepali.has_value() && columns.day >= 92.0F) {
      sheet.text(
          columns.at(i + 1) - 8.0F, kNames / 2.0F, std::to_string(nepali->day),
          {.size = Tokens::typeCaption.size, .color = second}, 20.0F, TextAlign::End
      );
    }
    sheet.add(
        time_parts::target(
            {.width = columns.day - 4.0F,
             .height = kNames - 8.0F,
             .radius = Tokens::radiusR8,
             .name = dayTitle(date),
             .tooltip = dayTitle(date),
             .onClick = [this, date] { m_actions.show(date); }},
            s
        ),
        columns.at(i) + 2.0F, 4.0F, 2
    );
  }
  std::array<int, 7> hidden{};
  for (std::size_t i = 0; i < bars.size(); ++i) {
    const TimeEvent& event = bars[i];
    if (lanes[i] >= kMostLanes || (lanes[i] == kMostLanes - 1 && std::ranges::any_of(lanes, [&](std::size_t lane) {
                                     return lane >= kMostLanes;
                                   }))) {
      for (int column = covers[i].first; column <= covers[i].last; ++column) {
        ++hidden[static_cast<std::size_t>(column)];
      }
      continue;
    }
    bar(sheet, event, columns.at(covers[i].first) + 3.0F, kNames + static_cast<float>(lanes[i]) * kLane,
        columns.day * static_cast<float>(covers[i].last - covers[i].first + 1) - 5.0F, now);
  }
  for (int i = 0; i < 7; ++i) {
    if (const int count = hidden[static_cast<std::size_t>(i)]; count > 0) {
      more(
          sheet, count, first + days{i}, columns.at(i) + 3.0F, kNames + static_cast<float>(kMostLanes - 1) * kLane,
          columns.day - 5.0F
      );
    }
  }
  page->addChild(std::move(head));
  page->addChild(time_parts::line(s));

  if (!std::exchange(m_weekPlaced, true)) {
    // An hour over the first plan of the week, seven at the latest, but with now on the screen.
    int from = 7 * 60;
    for (const TimeEvent& event : timed) {
      const local_days own = dayOf({}, event.span.from);
      from = std::min(from, std::max(static_cast<int>((localTime({}, event.span.from) - own).count() / 60) - 60, 0));
    }
    float offset = WeekGrid::yOf(from) - kTop;
    if (today >= first && today <= last) {
      const float line = WeekGrid::yOf(static_cast<int>((localTime({}, now) - today).count() / 60));
      offset = std::max(offset, line - (height / s - high - 90.0F) + 60.0F);
    }
    m_weekScroll.offset = offset * s;
  }
  auto scroll = ui::scrollView(
      {.state = &m_weekScroll,
       .contentScale = s,
       .scrollbarAutoHide = true,
       .viewportPaddingH = 0.0F,
       .viewportPaddingV = 0.0F,
       .flexGrow = 1.0F}
  );
  m_weekFirst = first;
  m_weekX = columns.x;
  m_weekDay = columns.day;
  m_weekGrid = scroll->content()->addChild(
      std::make_unique<WeekGrid>(WeekGrid::Props{
          .columns = columns,
          .events = std::move(timed),
          .city = city,
          .now = now,
          .width = room,
          .scale = s,
          .onEdit = m_actions.edit,
          .onCreate = m_actions.create,
          .onMove = m_actions.move,
          .onRemove = m_actions.remove,
          .onBusy =
              [this](bool busy) {
                m_busy = busy;
                if (!busy) {
                  m_actions.settled();
                }
              },
          .onChanged = m_actions.changed,
      })
  );
  page->addChild(std::move(scroll));
  return page;
}

std::string TimePages::weekPlace() const {
  if (m_weekGrid == nullptr) {
    return {};
  }
  float x = 0.0F;
  float y = 0.0F;
  Node::mapToScene(m_weekGrid, m_weekX * m_scale, WeekGrid::yOf(0) * m_scale, x, y);
  return std::format(
      "{:%F} at {:.0f},{:.0f} day {:.0f} hour {:.0f}", m_weekFirst, x, y, m_weekDay * m_scale, kHourHeight * m_scale
  );
}
