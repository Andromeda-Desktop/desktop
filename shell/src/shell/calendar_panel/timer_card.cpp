#include "shell/calendar_panel/timer_card.h"

#include "core/deferred_call.h"
#include "countdown/countdown_service.h"
#include "i18n/i18n.h"
#include "render/scene/countdown_ring_node.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "ui/controls/glyph.h"
#include "ui/controls/label.h"
#include "ui/controls/separator.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <array>
#include <ranges>
#include <utility>

namespace {

  using namespace std::chrono_literals;

  constexpr auto kLengths = std::to_array<std::chrono::milliseconds>({5min, 10min, 15min, 25min});

  // The first timer's ring; a further one's stands on its centre line, so both texts start at one edge.
  TOKENS_LIVE(kRing, Tokens::sizeControlXl);
  TOKENS_LIVE(kSmallRing, Tokens::sizeControlS);
  constexpr float kRingLine = 3.5F;
  constexpr float kSmallRingLine = 2.0F;
  // The empty edge each symbol here has inside its 16 px box: left out of the gap to the word, which goes by what is drawn.
  constexpr float kSymbolEdge = 3.0F;
  TOKENS_LIVE(kRoundButton, Tokens::sizeControlS + Tokens::spaceP4);

  std::string timeLeft(const countdown::Item& timer, const countdown::Clock& now) {
    return countdown::clockText(countdown::left(timer, now));
  }

} // namespace

// A panel builds the card before it stands on its surface: the arc takes the color of its role again on another tone.
class TimerCard::Ring final : public CountdownRingNode {
public:
  void setRole(ColorRole role) {
    m_role = role;
    applyPalette();
  }

protected:
  void onPaletteToneChanged() override { applyPalette(); }

private:
  void applyPalette() { setColor(resolveColorSpec(colorSpecFromRole(m_role), this)); }

  ColorRole m_role = ColorRole::Accent;
};

TimerCard::TimerCard(CountdownService& timers, Hooks hooks) : m_timers(timers), m_hooks(std::move(hooks)) {
  // Deferred: the change may come from a button that the rebuild destroys.
  m_timers.addChangeCallback([this, alive = std::weak_ptr<int>(m_alive)] {
    if (!alive.expired() && m_active) {
      DeferredCall::callLaterIfAlive(m_alive, [this] {
        rebuild();
        m_hooks.refresh();
      });
    }
  });
  // The rings keep a fixed color, and a paused timer has no next second to bring the new one.
  m_paletteConn = paletteChanged().connect([this] {
    if (m_active) {
      setTimes(m_timers.now());
    }
  });
}

TimerCard::~TimerCard() = default;

std::unique_ptr<Flex> TimerCard::create(float scale, std::optional<float> padding) {
  m_scale = scale;
  auto card = ui::column({.align = FlexAlign::Stretch, .padding = padding.value_or(Tokens::componentTilePadding) * scale});
  // The rows have a column of their own: a rebuild empties it, and the card's fill is a child of the card.
  card->addChild(ui::column({.out = &m_rowsBox, .align = FlexAlign::Stretch, .gap = Tokens::spaceP12 * scale}));
  rebuild();
  return card;
}

void TimerCard::setActive(bool active) {
  m_active = active;
  m_choosing = false;
  if (!active) {
    m_second.stop();
    return;
  }
  rebuild();
}

void TimerCard::rebuild() {
  if (m_rowsBox == nullptr) {
    return;
  }
  while (!m_rowsBox->children().empty()) {
    (void)m_rowsBox->removeChild(m_rowsBox->children().back().get());
  }
  m_rows.clear();
  const auto timers = m_timers.timers().sorted();
  if (timers.empty()) {
    m_choosing = false;
    m_rowsBox->addChild(ui::label({
        .text = i18n::tr("timer.title"),
        .fontSize = Tokens::typeFootnote.size * m_scale,
        .fontWeight = FontWeight::SemiBold,
        .color = colorSpecFromRole(ColorRole::Label2),
        .maxLines = 1,
    }));
    m_rowsBox->addChild(makeLengths());
    return;
  }
  m_rows.reserve(timers.size());
  m_rowsBox->addChild(makeFirst(timers.front()));
  m_rowsBox->addChild(makeButtons(timers.front()));
  if (m_choosing) {
    m_rowsBox->addChild(makeLengths());
  }
  for (const countdown::Item& timer : timers | std::views::drop(1)) {
    m_rowsBox->addChild(ui::separator({}));
    m_rowsBox->addChild(makeFurther(timer));
  }
  setTimes(m_timers.now());
  count();
}

void TimerCard::count() {
  if (!m_active || !m_timers.timers().has(countdown::State::Running)) {
    m_second.stop();
    return;
  }
  // The next moment one of the times shows another second, so none lags behind the bar's.
  const countdown::Clock now = m_timers.now();
  std::chrono::milliseconds wait = 1s;
  for (const Row& row : m_rows) {
    const countdown::Item* timer = m_timers.timers().find(row.id);
    if (timer != nullptr && timer->state == countdown::State::Running) {
      wait = std::min(wait, (countdown::left(*timer, now) - 1ms) % 1000 + 1ms);
    }
  }
  m_second.start(std::max(wait, 20ms), [this] {
    setTimes(m_timers.now());
    count();
    m_hooks.redraw();
  });
}

void TimerCard::setTimes(const countdown::Clock& now) {
  for (const Row& row : m_rows) {
    const countdown::Item* timer = m_timers.timers().find(row.id);
    if (timer == nullptr) {
      continue;
    }
    const bool done = timer->state == countdown::State::Done;
    const bool paused = timer->state == countdown::State::Paused;
    row.ring->setRole(paused ? ColorRole::Label2 : ColorRole::Accent);
    row.ring->setProgress(
        done ? 1.0F
             : static_cast<float>(
                   static_cast<double>(countdown::left(*timer, now).count()) / static_cast<double>(timer->total.count())
               )
    );
    const std::string time = m_timers.endText(*timer);
    const auto after = [&](const std::string& first) {
      return first.empty() ? (paused ? i18n::tr("timer.is-paused") : i18n::tr(done ? "timer.ended-at" : "timer.ends-at", "time", time))
          : paused         ? i18n::tr("timer.after-paused", "first", first)
                           : i18n::tr(done ? "timer.after-ended" : "timer.after-ends", "first", first, "time", time);
    };
    if (row.time != nullptr) {
      row.time->setText(done ? i18n::tr("timer.done") : timeLeft(*timer, now));
      row.detail->setText(after(timer->name));
    } else {
      row.detail->setText(after(done ? std::string{} : timeLeft(*timer, now)));
    }
  }
}

std::unique_ptr<Node> TimerCard::makeRing(float size, float thickness, float symbol, Row& row) const {
  auto ring = ui::row({
      .align = FlexAlign::Center,
      .justify = FlexJustify::Center,
      .radius = size * m_scale * 0.5F,
      .border = colorSpecFromRole(ColorRole::Fill2),
      .borderWidth = thickness * m_scale,
      .width = size * m_scale,
      .height = size * m_scale,
  });
  ring->addChild(ui::glyph({
      .glyph = "hourglass",
      .glyphSize = symbol * m_scale,
      .color = colorSpecFromRole(ColorRole::Label1),
  }));
  auto arc = std::make_unique<Ring>();
  arc->setParticipatesInLayout(false);
  arc->setFrameSize(size * m_scale, size * m_scale);
  arc->setThickness(thickness * m_scale);
  row.ring = static_cast<Ring*>(ring->addChild(std::move(arc)));
  return ring;
}

std::unique_ptr<Flex> TimerCard::makeLengths() {
  auto row = ui::row({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * m_scale});
  const auto add = [this, &row](std::string text, std::function<void()> onClick) {
    row->addChild(ui::button({
        .text = std::move(text),
        .fontSize = Tokens::typeFootnote.size * m_scale,
        .variant = ButtonVariant::Tonal,
        .minWidth = 0.0F,
        .minHeight = Tokens::sizeControlM * m_scale,
        .paddingH = 0.0F,
        .radius = Tokens::sizeControlM * m_scale * 0.5F,
        .flexGrow = 1.0F,
        .onClick = std::move(onClick),
    }));
  };
  for (const auto length : kLengths) {
    add(i18n::tr("timer.minutes", "count", std::chrono::duration_cast<std::chrono::minutes>(length).count()), [this, length] {
      m_choosing = false;
      (void)m_timers.start(length, {});
    });
  }
  add(i18n::tr("timer.other"), [this] { m_hooks.other(); });
  return row;
}

std::unique_ptr<Flex> TimerCard::makeFirst(const countdown::Item& timer) {
  Row& row = m_rows.emplace_back(Row{.id = timer.id});
  auto out = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * m_scale});
  out->addChild(makeRing(kRing, kRingLine, Tokens::sizeSymbol, row));
  out->addChild(ui::column(
      {.align = FlexAlign::Start, .flexGrow = 1.0F},
      ui::label({
          .out = &row.time,
          .fontSize = Tokens::typeTitle1.size * m_scale,
          .fontWeight = FontWeight::SemiBold,
          .fontFeatures = std::string("tnum"),
          .color = colorSpecFromRole(ColorRole::Label1),
          .maxLines = 1,
      }),
      ui::label({
          .out = &row.detail,
          .fontSize = Tokens::typeFootnote.size * m_scale,
          .color = colorSpecFromRole(ColorRole::Label2),
          .maxLines = 1,
          .ellipsize = TextEllipsize::End,
      })
  ));
  row.time->setLineHeight(Tokens::typeTitle1.line * m_scale);
  row.detail->setLineHeight(Tokens::typeFootnote.line * m_scale);
  out->addChild(ui::button({
      .glyph = m_choosing ? "x" : "plus",
      .glyphSize = Tokens::sizeSymbol * m_scale,
      .variant = ButtonVariant::Tonal,
      .tooltip = i18n::tr(m_choosing ? "timer.close" : "timer.new"),
      .minWidth = Tokens::sizeControlM * m_scale,
      .minHeight = Tokens::sizeControlM * m_scale,
      .padding = 0.0F,
      .radius = Tokens::sizeControlM * m_scale * 0.5F,
      .onClick = [this] {
        m_choosing = !m_choosing;
        DeferredCall::callLaterIfAlive(m_alive, [this] {
          rebuild();
          m_hooks.refresh();
        });
      },
  }));
  return out;
}

void TimerCard::toggle(std::uint32_t id) { (void)(m_timers.pause(id) || m_timers.resume(id)); }

std::unique_ptr<Flex> TimerCard::makeButtons(const countdown::Item& timer) {
  auto row = ui::row({.align = FlexAlign::Stretch, .gap = Tokens::spaceP8 * m_scale});
  const auto add = [this, &row](std::string text, const char* glyph, ButtonVariant variant, std::function<void()> onClick) {
    const float edge = glyph != nullptr ? kSymbolEdge : 0.0F;
    row->addChild(ui::button({
        .text = std::move(text),
        .glyph = glyph != nullptr ? std::optional<std::string>(glyph) : std::nullopt,
        .fontSize = Tokens::typeHeadline.size * m_scale,
        .glyphSize = Tokens::sizeSymbol * m_scale,
        .variant = variant,
        .minWidth = 0.0F,
        .minHeight = Tokens::sizeControlM * m_scale,
        .paddingH = Tokens::spaceP8 * m_scale,
        .gap = (Tokens::spaceP8 - edge) * m_scale,
        .radius = Tokens::sizeControlM * m_scale * 0.5F,
        .flexGrow = 1.0F,
        .onClick = std::move(onClick),
    }));
  };
  const auto more = [this, id = timer.id] { (void)m_timers.add(id, 1min); };
  const auto stop = [this, id = timer.id] { (void)m_timers.stop(id); };
  if (timer.state == countdown::State::Done) {
    add(i18n::tr("timer.stop"), nullptr, ButtonVariant::Primary, stop);
    add(i18n::tr("timer.one-more"), nullptr, ButtonVariant::Tonal, more);
    return row;
  }
  const bool paused = timer.state == countdown::State::Paused;
  add(i18n::tr(paused ? "timer.resume" : "timer.pause"), paused ? "player-play" : "player-pause", ButtonVariant::Tonal,
      [this, id = timer.id] { toggle(id); });
  add(i18n::tr("timer.one-more"), nullptr, ButtonVariant::Tonal, more);
  add(i18n::tr("timer.stop"), "x", ButtonVariant::Tonal, stop);
  return row;
}

std::unique_ptr<Flex> TimerCard::makeFurther(const countdown::Item& timer) {
  Row& row = m_rows.emplace_back(Row{.id = timer.id});
  auto out = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP12 * m_scale});
  auto lead = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .width = kRing * m_scale});
  lead->addChild(makeRing(kSmallRing, kSmallRingLine, Tokens::sizeSymbolInline, row));
  out->addChild(std::move(lead));
  Label* name = nullptr;
  out->addChild(ui::column(
      {.align = FlexAlign::Start, .flexGrow = 1.0F},
      ui::label({
          .out = &name,
          .text = timer.name.empty() ? countdown::lengthText(timer.total) : timer.name,
          .fontSize = Tokens::typeHeadline.size * m_scale,
          .fontWeight = FontWeight::SemiBold,
          .color = colorSpecFromRole(ColorRole::Label1),
          .maxLines = 1,
          .ellipsize = TextEllipsize::End,
      }),
      ui::label({
          .out = &row.detail,
          .fontSize = Tokens::typeFootnote.size * m_scale,
          .fontFeatures = std::string("tnum"),
          .color = colorSpecFromRole(ColorRole::Label2),
          .maxLines = 1,
          .ellipsize = TextEllipsize::End,
      })
  ));
  name->setLineHeight(Tokens::typeHeadline.line * m_scale);
  row.detail->setLineHeight(Tokens::typeFootnote.line * m_scale);
  const auto button = [this](const char* glyph, const char* tooltip, std::function<void()> onClick) {
    return ui::button({
        .glyph = glyph,
        .glyphSize = Tokens::sizeSymbol * m_scale,
        .variant = ButtonVariant::Tonal,
        .tooltip = i18n::tr(tooltip),
        .minWidth = kRoundButton * m_scale,
        .minHeight = kRoundButton * m_scale,
        .padding = 0.0F,
        .radius = kRoundButton * m_scale * 0.5F,
        .onClick = std::move(onClick),
    });
  };
  auto buttons = ui::row({.align = FlexAlign::Center, .gap = Tokens::spaceP8 * m_scale});
  const bool paused = timer.state == countdown::State::Paused;
  if (timer.state != countdown::State::Done) {
    buttons->addChild(button(
        paused ? "player-play" : "player-pause", paused ? "timer.resume" : "timer.pause", [this, id = timer.id] { toggle(id); }
    ));
  }
  buttons->addChild(button("x", "timer.stop", [this, id = timer.id] { (void)m_timers.stop(id); }));
  out->addChild(std::move(buttons));
  return out;
}
