#include "core/input/key_symbols.h"
#include "i18n/i18n.h"
#include "render/scene/accessible.h"
#include "time_pages.h"
#include "time_parts.h"
#include "time_ruler.h"
#include "time_words.h"
#include "ui/builders.h"
#include "ui/controls/focus_ring.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <utility>

using namespace time_rules;
using namespace time_words;
using std::chrono::days;
using std::chrono::local_days;
using time_parts::ink;
using time_parts::onInk;
using time_parts::Sheet;

namespace {

  constexpr float kNames = 188.0F;
  constexpr float kNamesNarrow = 132.0F;
  constexpr float kWide = 640.0F;
  constexpr float kClock = 84.0F;
  constexpr float kTop = 36.0F;
  constexpr std::int64_t kStep = 15 * kMinute;

  // Everyone's day under each other on the user's clock, with the hour that is
  // picked as a blue column. A press or the arrow keys move the column in place:
  // a rebuild would wait for the button to come up.
  class WorldRuler final : public Node {
  public:
    struct Props {
      std::vector<City> cities; // the user first
      std::vector<TimeEvent> events;
      Span day;
      Span hour;
      std::int64_t now = 0;
      float width = 0.0F; // logical px
      float scale = 1.0F;
      std::function<void(const Span& hour)> onHour;
      std::function<void(std::size_t city)> onCity;
    };

    explicit WorldRuler(Props props) : m_props(std::move(props)), m_sheet(*this, m_props.scale) {
      const float names = m_props.width >= kWide ? kNames : kNamesNarrow;
      m_axis = {.span = m_props.day, .x = names, .width = m_props.width - names};
      const float bottom = kTop + kClock * static_cast<float>(m_props.cities.size()) - 12.0F;
      setSize(m_props.width * m_props.scale, bottom * m_props.scale);
      build(bottom);
      show();
    }

    [[nodiscard]] InputArea* area() const noexcept { return m_area; }

  protected:
    void doLayout(Renderer& renderer) override {
      Node::doLayout(renderer);
      placeRing();
    }

  private:
    void build(float bottom) {
      const ColorSpec second = colorSpecFromRole(ColorRole::Label2);
      const float s = m_props.scale;
      m_column = &m_sheet.box(0.0F, 22.0F, 1.0F, bottom - 22.0F, 10.0F, colorSpecFromRole(ColorRole::Accent, 0.13F));
      for (std::size_t i = 0; i < m_props.cities.size(); ++i) {
        const City& city = m_props.cities[i];
        const float y = kTop + kClock * static_cast<float>(i);
        if (i > 0) {
          m_sheet.box(0.0F, y - 16.0F, m_props.width, 1.0F, 0.0F, colorSpecFromRole(ColorRole::Separator));
        }
        auto name = ui::column(
            {.align = FlexAlign::Stretch,
             .gap = Tokens::spaceP4 * s,
             .paddingV = Tokens::spaceP4 * s,
             .paddingH = Tokens::spaceP8 * s,
             .radius = Style::scaledRadius(Tokens::radiusR8, s),
             .width = (m_axis.x - 12.0F) * s,
             .onClick = [this, i] { m_props.onCity(i); },
             .hoverFill = colorSpecFromRole(ColorRole::Fill1)}
        );
        name->addChild(
            time_parts::text(
                clock(city.zone, m_props.now), {.size = Tokens::typeTitle1.size, .weight = FontWeight::SemiBold}, s
            )
        );
        auto place = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
        place->addChild(time_parts::text(city.name, {.weight = FontWeight::SemiBold}, s));
        auto who = time_parts::text(i == 0 ? tr("you") : city.who, {.color = second}, s);
        who->setFlexGrow(1.0F); // cut at its end where the ruler begins
        place->addChild(std::move(who));
        name->addChild(std::move(place));
        m_sheet.add(std::move(name), -8.0F, y - 6.0F);
        m_marks.emplace_back(
            m_sheet, m_axis, city,
            TimeMarks::Style{
                .top = y, .step = m_axis.hour() >= 24.0F ? kStep : 30 * kMinute, .every = m_axis.every(72.0F)
            },
            m_props.now
        );
        // What the window is there; the user's own is on top of the column.
        m_there.push_back(
            i == 0 ? nullptr
                   : &m_sheet.text(
                         0.0F, y + 38.0F, {},
                         {.size = Tokens::typeFootnote.size,
                          .weight = FontWeight::SemiBold,
                          .color = colorSpecFromRole(ColorRole::AccentText)},
                         104.0F, TextAlign::Center, 2
                     )
        );
      }
      plans();
      const float now = m_axis.at(m_props.now);
      m_sheet.box(now - 1.0F, 20.0F, 2.0F, bottom - 20.0F, 1.0F, ink(), 1);
      m_sheet.box(now - 23.0F, 0.0F, 46.0F, 20.0F, 10.0F, ink(), 1);
      m_sheet.text(
          now, 10.0F, clock({}, m_props.now),
          {.size = Tokens::typeFootnote.size, .weight = FontWeight::SemiBold, .color = onInk()}, 46.0F,
          TextAlign::Center, 2
      );
      m_pill = &m_sheet.box(0.0F, 0.0F, 112.0F, 20.0F, 10.0F, colorSpecFromRole(ColorRole::Accent), 3);
      m_pillText = &m_sheet.text(
          0.0F, 10.0F, {},
          {.size = Tokens::typeFootnote.size,
           .weight = FontWeight::SemiBold,
           .color = colorSpecFromRole(ColorRole::OnAccent)},
          112.0F, TextAlign::Center, 4
      );

      auto area = ui::inputArea({.cursorShape = CursorShape::Pointer, .focusable = true, .tabStop = true});
      area->setTabFocusKey("time.ruler");
      area->setFrameSize(m_axis.width * s, bottom * s);
      area->setOnPress([this](const InputArea::PointerData& data) {
        if (data.pressed) {
          pick(data.localX);
        }
      });
      area->setOnMotion([this](const InputArea::PointerData& data) {
        if (m_area->pressed()) {
          pick(data.localX);
        }
      });
      const auto arrow = [this](const InputArea::KeyData& key) {
        const bool left = KeySymbol::isLeft(key.sym);
        if (!key.pressed || (!left && !KeySymbol::isRight(key.sym))) {
          return;
        }
        move(m_props.hour.from + (left ? -kStep : kStep));
      };
      area->setOnKeyDown(arrow);
      area->setOnFocusGain([this] { placeRing(); });
      area->setOnFocusLoss([this] { placeRing(); });
      area->setOnFocusVisibleChange([this] { placeRing(); });
      area->setAccessible({.role = AccessibleRole::Slider, .name = tr("ruler.name")});
      m_area = static_cast<InputArea*>(&m_sheet.add(std::move(area), m_axis.x, 0.0F, 5));
    }

    void plans() {
      const float y = kTop + 50.0F;
      float first = m_axis.x + m_axis.width;
      for (const TimeEvent& event : m_props.events) {
        if (event.allDay) {
          continue;
        }
        const float x0 = std::max(m_axis.at(event.span.from), m_axis.x);
        const float x1 = std::min(m_axis.at(event.span.to), m_axis.x + m_axis.width);
        first = std::min(first, x0);
        m_sheet.box(
            x0, y, std::max(x1 - x0 - 1.0F, 5.0F), 5.0F, 2.5F,
            event.quiet ? colorSpecFromRole(ColorRole::Label3) : ink(), 1
        );
      }
      if (first - m_axis.x >= 72.0F && first < m_axis.x + m_axis.width) {
        m_sheet.text(
            first - 8.0F, y + 2.5F, tr("your-plans"),
            {.size = Tokens::typeCaption.size,
             .weight = FontWeight::Medium,
             .color = colorSpecFromRole(ColorRole::Label2)},
            64.0F, TextAlign::End
        );
      }
    }

    void pick(float localX) { move(m_axis.timeAt(m_axis.x + localX / m_props.scale) - kHour / 2); }

    void move(std::int64_t from) {
      const std::int64_t length = kHour;
      from = m_props.day.from + (from - m_props.day.from + kStep / 2) / kStep * kStep;
      from = std::clamp(from, m_props.day.from, m_props.day.to - length);
      const Span hour{.from = from, .to = from + length};
      if (hour == m_props.hour) {
        return;
      }
      m_props.hour = hour;
      show();
      m_props.onHour(hour);
    }

    void show() {
      const float s = m_props.scale;
      const Span& hour = m_props.hour;
      const float x0 = m_axis.at(hour.from) - 2.0F;
      const float wide = m_axis.at(hour.to) - m_axis.at(hour.from) + 4.0F;
      m_column->setPosition(std::round(x0 * s), m_column->y());
      m_column->setSize(wide * s, m_column->height());
      const float middle = x0 + wide / 2.0F;
      const auto centre = [&](Node& node, float width, float at) {
        at = std::clamp(at, m_axis.x + width / 2.0F, m_axis.x + m_axis.width - width / 2.0F);
        node.setPosition(std::round((at - width / 2.0F) * s), node.y());
      };
      // The two pills stand side by side: the window's goes to its own side of
      // now, or where there is room.
      constexpr float kPill = 112.0F;
      constexpr float kApart = (kPill + 46.0F) / 2.0F + 4.0F;
      const float now = m_axis.at(m_props.now);
      float pill = middle;
      if (std::abs(middle - now) < kApart) {
        const bool fitsAfter = now + kApart + kPill / 2.0F <= m_axis.x + m_axis.width;
        const bool fitsBefore = now - kApart - kPill / 2.0F >= m_axis.x;
        pill = (middle >= now && fitsAfter) || !fitsBefore ? now + kApart : now - kApart;
      }
      centre(*m_pill, kPill, pill);
      centre(*m_pillText, kPill, pill);
      m_pillText->setText(range({}, hour));
      for (std::size_t i = 0; i < m_marks.size(); ++i) {
        // The text of the window stands where numbers would.
        m_marks[i].setWindow(hour, m_there[i] != nullptr ? 64.0F : 0.0F);
        if (m_there[i] != nullptr) {
          m_there[i]->setText(range(m_props.cities[i].zone, hour));
          centre(*m_there[i], 104.0F, middle);
        }
      }
      if (m_area != nullptr) {
        Accessible& spoken = m_area->accessibleState();
        spoken.description = range({}, hour);
        spoken.value = {
            .current = static_cast<double>(hour.from - m_props.day.from) / kHour,
            .minimum = 0.0,
            .maximum = static_cast<double>(m_props.day.length() - kHour) / kHour,
            .step = 0.25
        };
      }
    }

    void placeRing() {
      if (m_area != nullptr) {
        m_ring.sync(
            *this, FocusRing::wanted(m_area),
            {.x = m_area->x(),
             .y = m_area->y(),
             .width = m_area->width(),
             .height = m_area->height(),
             .radius = Style::scaledRadius(Tokens::radiusR8, m_props.scale)}
        );
      }
    }

    Props m_props;
    Sheet m_sheet;
    TimeAxis m_axis;
    Box* m_column = nullptr;
    Box* m_pill = nullptr;
    Label* m_pillText = nullptr;
    InputArea* m_area = nullptr;
    std::vector<TimeMarks> m_marks;
    std::vector<Label*> m_there; // null for the user
    FocusRing m_ring;
  };

} // namespace

std::unique_ptr<Node> TimePages::world(float width, float height, float scale) {
  m_scale = scale;
  const float s = scale;
  const std::int64_t now = std::time(nullptr);
  const local_days today = dayOf({}, now);
  const Span whole = dayIn({}, today);
  const std::vector<City> cities = m_data.everyone();
  auto page = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP24 * s});
  auto add = ui::button(
      {.text = tr("add-city"),
       .glyph = std::string("plus"),
       .glyphSize = Tokens::sizeSymbol * s,
       .controlHeight = Tokens::sizeControlM * s,
       .paddingH = Tokens::spaceP16 * s,
       .radius = Tokens::sizeControlM * s / 2.0F,
       .onClick = m_actions.addCity,
       .configure = [](Button& button) { button.setTabStop(true); }}
  );
  page->addChild(title(tr("world.title"), m_data.cities().empty() ? std::string() : tr("world.note"), std::move(add)));
  if (m_data.cities().empty()) {
    page->setGap(Tokens::spaceP32 * 3.0F * s);
    page->addChild(
        ui::emptyState({.glyph = "world", .title = tr("world.empty"), .body = tr("world.empty-hint"), .scale = s})
    );
    return scrolled(std::move(page), m_worldScroll, width, height);
  }

  const std::vector<TimeEvent> events = m_data.events(whole);
  if (hour.has_value() && (hour->from < whole.from || hour->to > whole.to)) {
    hour.reset(); // midnight passed
  }
  const Span shown = hour.value_or(bestHour(cities, whole, now)
                                       .value_or(
                                           Span{
                                               .from = std::min(now / kStep * kStep + kStep, whole.to - kHour),
                                               .to = std::min(now / kStep * kStep + kStep + kHour, whole.to)
                                           }
                                       ));
  const Story story = hourStory(cities, whole, shown, events);
  Label* titleLabel = nullptr;
  Label* noteLabel = nullptr;
  auto card = time_parts::hero(
      {.symbol = "users",
       .title = story.title,
       .note = story.note,
       .action = tr("make-event"),
       .onAction = [this, shown] { m_actions.plan(hour.value_or(shown)); },
       .titleOut = &titleLabel,
       .noteOut = &noteLabel},
      s
  );
  page->addChild(
      std::make_unique<WorldRuler>(WorldRuler::Props{
          .cities = cities,
          .events = events,
          .day = whole,
          .hour = shown,
          .now = now,
          .width = inner(width),
          .scale = s,
          .onHour =
              [this, cities, events, whole, titleLabel, noteLabel](const Span& picked) {
                hour = picked;
                const Story told = hourStory(cities, whole, picked, events);
                titleLabel->setText(told.title);
                noteLabel->setText(told.note);
                m_actions.changed();
              },
          .onCity = m_actions.editCity,
      })
  );
  page->addChild(std::move(card));

  // The next two weeks with anyone in the cities
  auto list = ui::column({.align = FlexAlign::Stretch});
  int calls = 0;
  for (const TimeEvent& event : m_data.events({.from = now, .to = dayIn({}, today + days{14}).to})) {
    const City* city = event.allDay ? nullptr : m_data.cityOf(event);
    if (city == nullptr || calls == 5) {
      continue;
    }
    ++calls;
    const local_days day = dayOf({}, event.span.from);
    const std::string note = day == today
        ? i18n::tr("time.today-for", "length", length(event.span.length()))
        : i18n::tr("time.day-at", "day", dayTitle(day), "time", clock({}, event.span.from));
    list->addChild(
        time_parts::row(
            {.time = day == today ? clock({}, event.span.from) : shortDay(day, today),
             .symbol = m_data.sign(event.calendar),
             .title = event.title,
             .note = note,
             .end = i18n::tr("time.for", "time", clock(city->zone, event.span.from), "name", whoOf(*city))},
            true, s
        )
    );
  }
  if (calls > 0) {
    auto box = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * s});
    box->addChild(time_parts::heading(tr("calls"), {}, s));
    box->addChild(std::move(list));
    page->addChild(std::move(box));
  }
  return scrolled(std::move(page), m_worldScroll, width, height);
}
