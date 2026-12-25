#include "i18n/i18n.h"
#include "render/scene/countdown_ring_node.h"
#include "time_pages.h"
#include "time_parts.h"
#include "time_words.h"
#include "timer_data.h"
#include "ui/builders.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <format>
#include <utility>

using namespace time_rules;
using namespace time_words;
using State = TimeTimer::State;

namespace {

  // The lengths to start one with; any other one is typed in search ("12 min").
  constexpr std::array kLengths{5, 10, 15, 25, 45};
  constexpr float kBigRing = 208.0F;
  constexpr float kBigLine = 8.0F;
  constexpr float kBigTime = 44.0F;
  constexpr float kSmallRing = 36.0F;
  constexpr float kSmallLine = 3.0F;

  // "Tea", or "10 min" for one without a name.
  std::string nameOf(const TimeTimer& timer) {
    return timer.name.empty() ? length(std::chrono::duration_cast<std::chrono::seconds>(timer.total).count()) : timer.name;
  }

  std::string whenOf(const TimeTimer& timer) {
    return timer.state == State::Paused ? tr("timer.paused")
        : timer.state == State::Done    ? i18n::tr("time.timer.ended", "time", clock({}, timer.ends))
                                        : i18n::tr("time.timer.ends", "time", clock({}, timer.ends));
  }

} // namespace

std::unique_ptr<Flex> TimePages::ring(float size, float thickness, TimerShown& shown) const {
  const float s = m_scale;
  auto track = ui::row(
      {.align = FlexAlign::Center,
       .justify = FlexJustify::Center,
       .radius = size * s * 0.5F,
       .border = colorSpecFromRole(ColorRole::Fill2),
       .borderWidth = thickness * s,
       .width = size * s,
       .height = size * s}
  );
  auto arc = std::make_unique<CountdownRingNode>();
  arc->setParticipatesInLayout(false);
  arc->setFrameSize(size * s, size * s);
  arc->setThickness(thickness * s);
  shown.ring = static_cast<CountdownRingNode*>(track->addChild(std::move(arc)));
  return track;
}

std::unique_ptr<Button>
TimePages::timerButton(const char* symbol, const std::string& says, bool words, std::function<void()> onClick) const {
  const float s = m_scale;
  const float side = Tokens::sizeControlL * s;
  auto button = ui::button(
      {.text = words ? says : std::string(),
       .glyph = std::string(symbol),
       .glyphSize = Tokens::sizeSymbol * s,
       .controlHeight = side,
       .variant = ButtonVariant::Tonal,
       .tooltip = words ? std::string() : says,
       .paddingH = (words ? Tokens::spaceP16 : 0.0F) * s,
       .radius = side / 2.0F,
       .onClick = std::move(onClick),
       .configure = [](Button& made) { made.setTabStop(true); }}
  );
  if (words) {
    button->setMinWidth(104.0F * s);
  } else {
    button->setMinWidth(side);
    button->setMaxWidth(side);
  }
  return button;
}

std::unique_ptr<Flex> TimePages::firstTimer(const TimeTimer& timer) {
  const float s = m_scale;
  const ColorSpec second = colorSpecFromRole(ColorRole::Label2);
  auto card = ui::column(
      {.align = FlexAlign::Center,
       .gap = Tokens::spaceP24 * s,
       .padding = Tokens::spaceP32 * s,
       .fill = colorSpecFromRole(ColorRole::Fill1),
       .radius = Style::scaledRadius(Tokens::radiusR16, s)}
  );
  TimerShown shown{.id = timer.id};
  auto big = ring(kBigRing, kBigLine, shown);
  auto words = ui::column({.align = FlexAlign::Center, .gap = Tokens::spaceP4 * s});
  auto time = time_parts::text({}, {.size = kBigTime, .weight = FontWeight::SemiBold}, s);
  shown.time = static_cast<Label*>(words->addChild(std::move(time)));
  auto name = time_parts::text(nameOf(timer), {.weight = FontWeight::SemiBold}, s);
  name->setMaxWidth((kBigRing - 48.0F) * s);
  words->addChild(std::move(name));
  words->addChild(time_parts::text(whenOf(timer), {.size = Tokens::typeFootnote.size, .color = second}, s));
  big->addChild(std::move(words));
  card->addChild(std::move(big));

  auto buttons = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
  if (timer.state != State::Done) {
    m_timerButtons.push_back(buttons->addChild(pauseButton(timer, true)));
  }
  m_timerButtons.push_back(buttons->addChild(
      timerButton("plus", tr("timer.minute"), true, [this, id = timer.id] { m_actions.addMinute(id); })
  ));
  m_timerButtons.push_back(buttons->addChild(
      timerButton("x", tr("timer.stop"), true, [this, id = timer.id] { m_actions.stopTimer(id); })
  ));
  card->addChild(std::move(buttons));
  m_timersShown.push_back(shown);
  return card;
}

std::unique_ptr<Button> TimePages::pauseButton(const TimeTimer& timer, bool words) const {
  const bool paused = timer.state == State::Paused;
  return timerButton(
      paused ? "player-play" : "player-pause", tr(paused ? "timer.resume" : "timer.pause"), words,
      [this, id = timer.id, paused] { m_actions.holdTimer(id, !paused); }
  );
}

std::unique_ptr<Flex> TimePages::furtherTimer(const TimeTimer& timer) {
  const float s = m_scale;
  auto row = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * s});
  row->setPadding(Tokens::spaceP12 * s, 0.0F, Tokens::spaceP12 * s, 0.0F);
  TimerShown shown{.id = timer.id};
  row->addChild(ring(kSmallRing, kSmallLine, shown));
  auto words = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP2 * s, .flexGrow = 1.0F});
  words->addChild(time_parts::text(nameOf(timer), {.weight = FontWeight::SemiBold}, s));
  words->addChild(
      time_parts::text(whenOf(timer), {.size = Tokens::typeFootnote.size, .color = colorSpecFromRole(ColorRole::Label2)}, s)
  );
  row->addChild(std::move(words));
  auto time = time_parts::text({}, {.size = Tokens::typeTitle2.size, .weight = FontWeight::SemiBold}, s);
  shown.time = static_cast<Label*>(row->addChild(std::move(time)));
  if (timer.state != State::Done) {
    row->addChild(pauseButton(timer, false));
  }
  row->addChild(timerButton("x", tr("timer.stop"), false, [this, id = timer.id] { m_actions.stopTimer(id); }));
  m_timersShown.push_back(shown);
  return row;
}

std::unique_ptr<Node> TimePages::timers(const TimerData& data, float width, float height, float scale) {
  m_scale = scale;
  const float s = scale;
  auto page = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP24 * s});
  page->addChild(title(tr("timer.title"), data.timers().empty() ? std::string() : tr("timer.note"), timerViews(false)));
  if (data.stock() != TimerData::Stock::Ready) {
    const bool failed = data.stock() == TimerData::Stock::Failed;
    page->setGap(Tokens::spaceP32 * 3.0F * s);
    page->addChild(
        ui::emptyState(
            {.glyph = "hourglass",
             .title = tr(failed ? "timer.failed" : "timer.loading"),
             .body = failed ? tr("timer.failed-hint") : std::string(),
             .scale = s}
        )
    );
    return scrolled(std::move(page), m_timerScroll, width, height);
  }

  if (data.timers().empty()) {
    page->addChild(
        ui::emptyState({.glyph = "hourglass", .title = tr("timer.empty"), .body = tr("timer.empty-hint"), .scale = s})
    );
  } else {
    page->addChild(firstTimer(data.timers().front()));
  }
  if (data.timers().size() > 1) {
    auto list = ui::column({.align = FlexAlign::Stretch});
    for (auto timer = data.timers().begin() + 1; timer != data.timers().end(); ++timer) {
      if (timer != data.timers().begin() + 1) {
        list->addChild(time_parts::line(s));
      }
      list->addChild(furtherTimer(*timer));
    }
    page->addChild(std::move(list));
  }

  auto start = ui::column({.align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * s});
  start->addChild(time_parts::heading(tr("timer.start"), {}, s));
  auto lengths = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * s});
  for (const int minutes : kLengths) {
    m_timerButtons.push_back(lengths->addChild(
        ui::button(
            {.text = length(minutes * kMinute),
             .controlHeight = Tokens::sizeControlL * s,
             .variant = ButtonVariant::Tonal,
             .paddingH = Tokens::spaceP16 * s,
             .radius = Tokens::sizeControlL * s / 2.0F,
             .flexGrow = 1.0F,
             .onClick = [this, minutes] { m_actions.startTimer(minutes); },
             .configure = [](Button& button) { button.setTabStop(true); }}
        )
    ));
  }
  start->addChild(std::move(lengths));
  start->addChild(
      time_parts::text(tr("timer.typed"), {.color = colorSpecFromRole(ColorRole::Label2), .lines = 2}, s)
  );
  page->addChild(std::move(start));
  countTimers(data);
  return scrolled(std::move(page), m_timerScroll, width, height);
}

void TimePages::countTimers(const TimerData& data) {
  const TimeTimer::Length now = TimerData::boot();
  for (const TimerShown& shown : m_timersShown) {
    const auto timer = std::ranges::find(data.timers(), shown.id, &TimeTimer::id);
    if (timer != data.timers().end()) {
      shown.time->setText(timer->state == State::Done ? tr("timer.done") : TimeTimer::text(timer->leftAt(now)));
      const ColorRole color = timer->state == State::Paused ? ColorRole::Label2 : ColorRole::Accent;
      shown.ring->setColor(resolveColorSpec(colorSpecFromRole(color), shown.ring));
      shown.ring->setProgress(timer->share(now));
    }
  }
}

std::string TimePages::timerPlaces() const {
  std::string places;
  for (const Node* button : m_timerButtons) {
    float x = 0.0F;
    float y = 0.0F;
    Node::mapToScene(button, button->width() / 2.0F, button->height() / 2.0F, x, y);
    places += std::format(" {:.0f} {:.0f}", x, y);
  }
  if (m_timerViews != nullptr) {
    float x = 0.0F;
    float y = 0.0F;
    const float other = m_stopwatchView ? 0.25F : 0.75F;
    Node::mapToScene(m_timerViews, m_timerViews->width() * other, m_timerViews->height() / 2.0F, x, y);
    places += std::format(" {:.0f} {:.0f}", x, y);
  }
  return places;
}
