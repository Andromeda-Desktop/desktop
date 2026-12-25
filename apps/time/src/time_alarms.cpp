#include "alarm_data.h"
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
#include <utility>

using namespace time_rules;
using namespace time_words;
using std::chrono::local_days;
using State = TimeAlarm::State;

namespace {

  std::string nameOf(const TimeAlarm& alarm) { return alarm.name.empty() ? tr("alarm.unnamed") : alarm.name; }

  // "In 5 h 38 min", and "On Monday" when it is further than a day.
  std::string untilText(std::int64_t at, std::int64_t now) {
    return at - now <= 24 * kHour ? i18n::tr("time.alarm.in", "length", length(at - now))
                                  : i18n::tr("time.alarm.on", "day", weekdayOf(at));
  }

  // The next 24 hours as a ruler, with a flag where an alarm rings: the first is blue. What stands between now and it
  // is the night that is left.
  std::unique_ptr<Node> dayAhead(
      const std::vector<TimeAlarm>& alarms, const TimeAlarm* first, const City& home, std::int64_t now, float width,
      float s
  ) {
    constexpr float kPill = 46.0F;
    constexpr float kTop = 34.0F;
    constexpr float kBottom = 82.0F;
    auto node = std::make_unique<Node>();
    node->setSize(width * s, kBottom * s);
    time_parts::Sheet sheet(*node, s);
    const TimeAxis axis{.span = {.from = now, .to = now + 24 * kHour}, .x = 1.0F, .width = width - 2.0F};
    const TimeMarks marks(
        sheet, axis, home,
        {.top = kTop, .step = axis.hour() >= 24.0F ? 15 * kMinute : 30 * kMinute, .every = axis.every(72.0F)}, now
    );
    const auto flag = [&](std::int64_t at, const std::string& text, const ColorSpec& fill, const ColorSpec& over,
                          bool labelled, int z) {
      const float x = axis.at(at);
      sheet.box(x - 1.0F, 20.0F, 2.0F, kTop + 24.0F - 20.0F, 1.0F, fill, z);
      if (labelled) {
        const float middle = std::clamp(x, kPill / 2.0F, width - kPill / 2.0F);
        sheet.box(middle - kPill / 2.0F, 0.0F, kPill, 20.0F, 10.0F, fill, z);
        sheet.text(
            middle, 10.0F, text, {.size = Tokens::typeFootnote.size, .weight = FontWeight::SemiBold, .color = over},
            kPill, TextAlign::Center, z + 1
        );
      }
    };
    struct Ring {
      std::int64_t at = 0;
      bool first = false;
    };
    std::vector<Ring> rings;
    for (const TimeAlarm& alarm : alarms) {
      const std::int64_t at = alarm.state == State::Snoozed ? alarm.until : alarm.next;
      if (at > now && axis.span.holds(at)) {
        rings.push_back({.at = at, .first = &alarm == first});
      }
    }
    // The first one keeps its words; of two that are close the later one is a line alone.
    std::ranges::sort(rings, {}, [](const Ring& ring) { return std::pair{!ring.first, ring.at}; });
    std::vector<float> taken;
    const auto fits = [&](std::int64_t at) {
      const float middle = std::clamp(axis.at(at), kPill / 2.0F, width - kPill / 2.0F);
      const bool free =
          std::ranges::none_of(taken, [&](float other) { return std::abs(other - middle) < kPill + 4.0F; });
      if (free) {
        taken.push_back(middle);
      }
      return free;
    };
    for (const Ring& ring : rings) {
      flag(
          ring.at, clock({}, ring.at), ring.first ? colorSpecFromRole(ColorRole::Accent) : time_parts::ink(),
          ring.first ? colorSpecFromRole(ColorRole::OnAccent) : time_parts::onInk(), fits(ring.at), ring.first ? 5 : 3
      );
    }
    if (rings.empty() || !rings.front().first || taken.size() == rings.size()) {
      flag(now, clock({}, now), time_parts::ink(), time_parts::onInk(), fits(now), 1);
    }
    node->setAccessible({.role = AccessibleRole::Image, .name = tr("alarm.ruler")});
    return node;
  }

} // namespace

std::unique_ptr<Node>
TimePages::alarms(const AlarmData& data, const Field& shown, int firstWeekday, float width, float height, float scale) {
  m_scale = scale;
  const float s = scale;
  const std::int64_t now = std::time(nullptr);
  const local_days today = dayOf({}, now);
  const ColorSpec second = colorSpecFromRole(ColorRole::Label2);
  const TimeAlarm* const first = data.first();
  auto page = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP24 * s});

  auto end = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
  said(*end, shown);
  if (data.stock() == AlarmData::Stock::Ready) {
    end->addChild(
        ui::button(
            {.text = tr("alarm.new"),
             .glyph = std::string("plus"),
             .glyphSize = Tokens::sizeSymbol * s,
             .controlHeight = Tokens::sizeControlM * s,
             .paddingH = Tokens::spaceP16 * s,
             .radius = Tokens::sizeControlM * s / 2.0F,
             .onClick = m_actions.newAlarm,
             .configure = [](Button& button) { button.setTabStop(true); }}
        )
    );
  }
  page->addChild(title(tr("alarm.title"), data.alarms().empty() ? std::string() : tr("alarm.note"), std::move(end)));
  const auto empty = [&](const char* symbol, const char* name, const char* hint) {
    page->setGap(Tokens::spaceP32 * 3.0F * s);
    page->addChild(
        ui::emptyState(
            {.glyph = symbol, .title = tr(name), .body = hint != nullptr ? tr(hint) : std::string(), .scale = s}
        )
    );
    return scrolled(std::move(page), m_alarmScroll, width, height);
  };
  if (data.stock() == AlarmData::Stock::Loading) {
    return empty("alarm", "alarm.loading", nullptr);
  }
  if (data.stock() == AlarmData::Stock::Failed) {
    return empty("alarm-off", "alarm.failed", "alarm.failed-hint");
  }
  if (data.alarms().empty()) {
    return empty("alarm", "alarm.empty", "alarm.empty-hint");
  }

  // The ruler and the card stay when the last alarm is turned off, so that the switches keep their place.
  page->addChild(dayAhead(data.alarms(), first, m_data.home(), now, inner(width), s));
  if (first == nullptr) {
    page->addChild(
        time_parts::hero(
            {.symbol = "alarm-off",
             .title = tr("alarm.none-on"),
             .note = tr("alarm.none-on-hint"),
             .action = {},
             .onAction = {}},
            s
        )
    );
  } else {
    const std::string name = nameOf(*first);
    const auto stop = [this, id = first->id] { m_actions.stopAlarm(id); };
    const std::string setFor =
        i18n::tr("time.alarm.set-for", "time", std::format("{:02}:{:02}", first->minute / 60, first->minute % 60));
    if (first->state == State::Ringing) {
      page->addChild(
          time_parts::hero(
              {.symbol = "bell-ringing",
               .title = i18n::tr("time.alarm.ringing", "name", name),
               .note = setFor,
               .action = tr("alarm.stop"),
               .onAction = stop},
              s
          )
      );
    } else if (first->state == State::Snoozed) {
      page->addChild(
          time_parts::hero(
              {.symbol = "zzz",
               .title = i18n::tr("time.alarm.again", "name", name, "time", clock({}, first->until)),
               .note = setFor,
               .action = tr("alarm.stop"),
               .onAction = stop},
              s
          )
      );
    } else {
      const local_days day = dayOf({}, first->next);
      const std::string at = clock({}, first->next);
      page->addChild(
          time_parts::hero(
              {.symbol = "alarm",
               .title = day == today ? i18n::tr("time.alarm.rings-today", "name", name, "time", at)
                   : day == today + std::chrono::days{1}
                   ? i18n::tr("time.alarm.rings-tomorrow", "name", name, "time", at)
                   : i18n::tr("time.alarm.rings", "name", name, "day", dayTitle(day), "time", at),
               .note = day <= today + std::chrono::days{1}
                   ? i18n::tr("time.alarm.in", "length", length(first->next - now))
                   : i18n::tr("time.alarm.in-days", "count", (day - today).count()),
               .action = {},
               .onAction = {}},
              s
          )
      );
    }
  }

  auto list = ui::column({.align = FlexAlign::Stretch});
  for (const TimeAlarm& alarm : data.alarms()) {
    const bool on = alarm.on || alarm.state != State::Waiting;
    const ColorSpec color = on ? colorSpecFromRole(ColorRole::Label1) : second;
    const std::string time = std::format("{:02}:{:02}", alarm.minute / 60, alarm.minute % 60);
    list->addChild(time_parts::line(s));
    auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP16 * s});
    row->setPadding(Tokens::spaceP12 * s, 0.0F, Tokens::spaceP12 * s, 0.0F);
    auto big =
        time_parts::text(time, {.size = Tokens::typeLarge.size, .weight = FontWeight::SemiBold, .color = color}, s);
    big->setMinWidth(92.0F * s);
    row->addChild(std::move(big));
    auto words = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP2 * s, .flexGrow = 1.0F});
    words->addChild(time_parts::text(nameOf(alarm), {.weight = FontWeight::SemiBold, .color = color}, s));
    std::string note = daysText(alarm.days, firstWeekday);
    if (alarm.days == 0 && alarm.next != 0) {
      note = tr(dayOf({}, alarm.next) == today ? "alarm.once-today" : "alarm.once-tomorrow");
    }
    words->addChild(time_parts::text(note, {.size = Tokens::typeFootnote.size, .color = second}, s));
    row->addChild(std::move(words));
    const std::string says = alarm.state == State::Ringing ? tr("alarm.now")
        : alarm.state == State::Snoozed ? i18n::tr("time.alarm.again-short", "time", clock({}, alarm.until))
        : alarm.next != 0               ? untilText(alarm.next, now)
                                        : tr("alarm.off");
    row->addChild(time_parts::text(says, {.color = second}, s));
    auto toggle = ui::toggle({.checkedImmediate = alarm.on, .scale = s, .onChange = [this, id = alarm.id](bool rings) {
                                m_actions.alarmOn(id, rings);
                              }});
    toggle->accessibleState().name = nameOf(alarm) + ", " + time;
    toggle->setColors(time_parts::inkToggle());
    toggle->setZIndex(2); // above the row's own target
    Node* const made = row->addChild(std::move(toggle));
    if (m_alarmSwitch == nullptr) {
      m_alarmSwitch = made;
    }
    row->setRowOutset(Tokens::spaceP8 * s);
    row->setRadius(Style::scaledRadius(Tokens::radiusR8, s));
    Flex* const body = row.get();
    row->setCover(
        time_parts::target(
            {.radius = Tokens::radiusR8,
             .name = i18n::tr("time.alarm.change", "name", nameOf(alarm), "time", time),
             .tooltip = {},
             .onClick = [this, id = alarm.id] { m_actions.editAlarm(id); },
             .onHover =
                 [body](bool over) { body->setFill(over ? colorSpecFromRole(ColorRole::Fill1) : clearColorSpec()); }},
            s
        )
    );
    list->addChild(std::move(row));
  }
  page->addChild(std::move(list));
  page->addChild(time_parts::text(tr(data.wakes() ? "alarm.wakes" : "alarm.awake"), {.color = second, .lines = 3}, s));
  return scrolled(std::move(page), m_alarmScroll, width, height);
}

std::string TimePages::alarmPlace() const {
  if (m_alarmSwitch == nullptr) {
    return {};
  }
  float x = 0.0F;
  float y = 0.0F;
  Node::mapToScene(m_alarmSwitch, m_alarmSwitch->width() / 2.0F, m_alarmSwitch->height() / 2.0F, x, y);
  return std::format("at {:.0f},{:.0f}", x, y);
}
