#include "shell/calendar_panel/timer_panel.h"

#include "calendar/calendar_service.h"
#include "config/config_service.h"
#include "config/locale_settings.h"
#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "countdown/countdown_service.h"
#include "i18n/i18n.h"
#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"
#include "shell/live_activity/center_pick.h"
#include "shell/panel/panel_manager.h"
#include "time/time_format.h"
#include "tokens/island_center.h"
#include "ui/builders.h"
#include "ui/controls/flex.h"
#include "ui/controls/label.h"
#include "ui/controls/separator.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <chrono>
#include <utility>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace {

  constexpr const char* kId = "timer";
  const float& kPadding = Tokens::spaceP16;
  const float& kGap = Tokens::spaceP12;

} // namespace

TimerPanel::TimerPanel(ConfigService& config, CountdownService& timers, CalendarService* calendar)
    : m_config(config), m_timers(timers), m_calendar(calendar),
      m_card(timers, {
                         .refresh = [] { PanelManager::instance().refreshPanel(kId); },
                         .redraw = [] { PanelManager::instance().requestRedraw(); },
                         .other = [] { PanelManager::instance().openPanel("launcher", PanelOpenRequest{.context = "timer "}); },
                     }) {
  m_timers.addChangeCallback([this, alive = std::weak_ptr<int>(m_alive)] {
    if (alive.expired() || !m_open) {
      return;
    }
    // Deferred: the change may come from a button of the card.
    DeferredCall::callLaterIfAlive(m_alive, [this] {
      if (m_open && m_had && m_timers.timers().empty()) {
        PanelManager::instance().closePanelById(kId); // its pill is gone
      }
    });
  });
  if (m_calendar != nullptr) {
    (void)m_calendar->addChangeCallback([this, alive = std::weak_ptr<int>(m_alive)] {
      if (!alive.expired() && m_open) {
        PanelManager::instance().refreshPanel(kId);
      }
    });
  }
}

TimerPanel::~TimerPanel() = default;

float TimerPanel::preferredWidth() const {
  return scaled(2.0F * Tokens::componentIslandCenterRestWidth + kPadding); // as wide as the card of everything live
}

float TimerPanel::preferredHeight() const { return 12.0F * preferredWidth(); } // the screen ends it

float TimerPanel::contentPadding() const noexcept { return kPadding; }

void TimerPanel::create() {
  const float scale = contentScale();
  auto column = ui::column({.out = &m_column, .align = FlexAlign::Stretch, .gap = kGap * scale});
  column->addChild(m_card.create(scale, 0.0F));

  const auto words = [scale](Label** out, std::string text, ColorRole color, FontWeight weight, float grow) {
    return ui::label({
        .out = out,
        .text = std::move(text),
        .fontSize = Tokens::typeFootnote.size * scale,
        .fontWeight = weight,
        .color = colorSpecFromRole(color),
        .maxLines = 1,
        .ellipsize = TextEllipsize::End,
        .flexGrow = grow,
    });
  };
  m_nextRule = column->addChild(ui::separator({}));
  auto next = ui::row({.out = &m_nextRow, .align = FlexAlign::Center, .gap = kGap * scale});
  // The symbol stands under the middle of the ring, the words under those of the timer.
  auto lead = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .width = Tokens::sizeControlXl * scale});
  lead->addChild(ui::glyph({
      .glyph = "calendar-event",
      .glyphSize = Tokens::sizeSymbol * scale,
      .color = colorSpecFromRole(ColorRole::Label2),
  }));
  next->addChild(std::move(lead));
  next->addChild(words(&m_nextEvent, {}, ColorRole::Label2, FontWeight::Medium, 1.0F));
  next->addChild(words(&m_nextTime, {}, ColorRole::Label1, FontWeight::SemiBold, 0.0F));
  m_nextTime->setFontFeatures("tnum");
  column->addChild(std::move(next));

  m_keysRule = column->addChild(ui::separator({}));
  auto keys = ui::row({.out = &m_keysRow, .align = FlexAlign::Center, .justify = FlexJustify::SpaceBetween});
  const auto key = [&](const char* cap, const std::string& word, Flex** out = nullptr, Label** outWord = nullptr) {
    auto pair = ui::row({.out = out, .align = FlexAlign::Center, .gap = Tokens::spaceP4 * scale});
    pair->addChild(ui::keycap({.text = cap, .scale = scale}));
    pair->addChild(words(outWord, word, ColorRole::Label2, FontWeight::Medium, 0.0F));
    keys->addChild(std::move(pair));
  };
  key("Space", i18n::tr("timer.pause"), &m_pauseKey, &m_pauseWord);
  key("+", i18n::tr("timer.minutes", "count", 1));
  key("Del", i18n::tr("timer.stop"));
  key("Esc", i18n::tr("timer.close"));
  column->addChild(std::move(keys));

  setRoot(std::move(column));
  if (m_animations != nullptr) {
    root()->setAnimationManager(m_animations);
  }
  sync();
}

void TimerPanel::onOpen(std::string_view /*context*/) {
  m_open = true;
  m_had = !m_timers.timers().empty();
  m_card.setActive(true);
}

void TimerPanel::onClose() {
  m_open = false;
  m_card.setActive(false);
  m_column = nullptr;
  clearReleasedRoot();
}

bool TimerPanel::handleGlobalKey(std::uint32_t sym, std::uint32_t modifiers, bool pressed, bool preedit) {
  if (!pressed || preedit || (modifiers & ~KeyMod::Shift) != 0 || m_timers.timers().empty()) {
    return false;
  }
  const countdown::Item first = m_timers.timers().sorted().front();
  switch (sym) {
  case XKB_KEY_space: {
    // On a button of the card Space presses that button.
    const InputDispatcher* input = InputDispatcher::owning(m_column);
    if (modifiers != 0 || first.state == countdown::State::Done || (input != nullptr && input->focusedArea() != nullptr)) {
      return false;
    }
    (void)(m_timers.pause(first.id) || m_timers.resume(first.id));
    return true;
  }
  case XKB_KEY_plus:
  case XKB_KEY_KP_Add:
    (void)m_timers.add(first.id, std::chrono::minutes(1));
    return true;
  case XKB_KEY_Delete:
  case XKB_KEY_KP_Delete:
    (void)m_timers.stop(first.id);
    return true;
  default:
    return false;
  }
}

void TimerPanel::sync() {
  if (m_column == nullptr) {
    return;
  }
  const auto now = std::chrono::system_clock::now();
  const CalendarEvent* event = m_calendar != nullptr && m_calendar->enabled() && m_calendar->hasData()
      ? center_pick::laterToday(m_calendar->snapshot().events, now, center_pick::dayEnd(now))
      : nullptr;
  if (event != nullptr) {
    m_nextEvent->setText(i18n::tr("timer.next-event", "event", event->title));
    m_nextTime->setText(formatLocalUnixTime(
        std::chrono::system_clock::to_time_t(event->start), localeSettings(m_config.config()).timeFormat
    ));
  }
  const auto timers = m_timers.timers().sorted();
  m_had = m_had || !timers.empty();
  const auto show = [](Node* node, bool shown) {
    node->setVisible(shown);
    node->setParticipatesInLayout(shown);
  };
  show(m_nextRule, event != nullptr);
  show(m_nextRow, event != nullptr);
  show(m_keysRule, !timers.empty());
  show(m_keysRow, !timers.empty());
  if (!timers.empty()) {
    show(m_pauseKey, timers.front().state != countdown::State::Done);
    m_pauseWord->setText(i18n::tr(timers.front().state == countdown::State::Paused ? "timer.resume" : "timer.pause"));
  }
}

float TimerPanel::measureContentHeight(Renderer& renderer, float contentWidth) {
  if (m_column == nullptr) {
    return 0.0F;
  }
  m_column->setSize(contentWidth, 0.0F);
  LayoutConstraints constraints;
  constraints.setExactWidth(contentWidth);
  return m_column->measure(renderer, constraints).height;
}

void TimerPanel::doLayout(Renderer& renderer, float width, float height) {
  if (m_column == nullptr) {
    return;
  }
  m_column->setSize(width, height);
  m_column->layout(renderer);
}

void TimerPanel::doUpdate(Renderer& /*renderer*/) { sync(); }
