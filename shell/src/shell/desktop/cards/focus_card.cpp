#include "shell/desktop/cards/focus_card.h"

#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "shell/desktop/cards/card_color.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/style.h"

#include <cmath>
#include <numbers>

namespace desktop_cards {

  namespace {

    using desktop_widgets::WidgetSize;

    constexpr float kSide = 160.0F;
    // A tick runs outwards from here, further when lit.
    constexpr float kTickFrom = 62.0F;
    constexpr float kTickTo = 67.0F;
    constexpr float kTickLitTo = 70.0F;
    constexpr float kTickWidth = 1.5F;
    constexpr float kTimeY = 50.0F;
    constexpr float kHoursY = 52.0F;
    constexpr float kWordY = 86.0F;
    constexpr float kSymbol = 20.0F;
    constexpr float kSymbolY = 114.0F;

  } // namespace

  FocusCard::FocusCard(FocusTimer& timer, std::chrono::seconds length)
      : WidgetCard(WidgetSize::Small), m_timer(timer), m_length(length) {}

  FocusCard::~FocusCard() = default;

  float FocusCard::cornerRadius() const { return Style::pillRadius(px(kSide), px(kSide)); }

  void FocusCard::build(Node& content) {
    if (!sampled()) {
      m_changed = m_timer.changed().connect([this] { requestUpdate(); });
    }
    m_glow = static_cast<Image*>(content.addChild(std::make_unique<Image>()));
    m_glow->setFit(ImageFit::Stretch);
    m_glow->setHitTestVisible(false);
    for (Box*& tick : m_ticks) {
      tick = static_cast<Box*>(content.addChild(ui::box({})));
      tick->setHitTestVisible(false);
    }
    m_time = addText(content);
    m_word = addText(content);
    m_symbol = static_cast<Image*>(content.addChild(std::make_unique<Image>()));
    m_symbol->setFit(ImageFit::Stretch);
    m_symbol->setHitTestVisible(false);
    m_reset = makeButton(content, [this] { m_timer.apply(focus_timer::Reset{}); });
    m_resetText = addText(*m_reset->node());
  }

  bool FocusCard::sync() {
    // A preview shows the timer at rest.
    FocusCardData card = focusCard(sampled() ? focus_timer::State{} : m_timer.state(), m_length, m_timer.now());
    const bool changed = !m_synced || card != m_card;
    m_card = std::move(card);
    m_synced = true;
    return changed;
  }

  std::optional<std::chrono::milliseconds> FocusCard::nextChange() const {
    return focusNextChange(m_timer.state(), m_timer.now());
  }

  void FocusCard::present(Renderer& renderer) {
    const bool paused = m_card.phase == FocusPhase::Paused;
    presentGlow(renderer);
    presentTicks();
    const float timeY = m_card.hours ? kHoursY : kTimeY;
    textCentred(
        *m_time, renderer, m_card.hours ? CardText::TimerHours : CardText::Timer, m_card.time, kFocusCentre, timeY,
        112.0F
    );
    textCentred(
        *m_word, renderer, CardText::Footnote,
        paused ? std::string() : i18n::tr("desktop-widgets.cards.focus.title"), kFocusCentre, kWordY, 96.0F, kInkDimmed
    );
    m_reset->setVisible(paused);
    if (paused) {
      const std::string reset = i18n::tr("desktop-widgets.cards.focus.reset");
      m_reset->place(px(1.0F), 48.0F, kWordY - 4.0F, 64.0F, 24.0F, 12.0F);
      m_reset->setName(reset);
      textCentred(*m_resetText, renderer, CardText::Footnote, reset, 32.0F, 4.0F, 60.0F);
    }
    presentSymbol(renderer);

    // The word keeps its lighter ink; the glow that can lie under each text is part of what stands behind it.
    CardInk time{.ink = white(kInk)};
    CardInk word{.ink = white(kInkDimmed)};
    if (m_card.phase != FocusPhase::Idle) {
      time.fill = glowUnder(*m_time, m_card.hours ? 24.0F : 32.0F, timeY, m_card.hours ? 28.0F : 36.0F);
      word.fill = glowUnder(paused ? *m_resetText : *m_word, 12.0F, kWordY, 16.0F);
    }
    setGlassInks({time, word});

    setCardAction(
        i18n::tr(
            m_card.phase == FocusPhase::Idle ? "desktop-widgets.cards.focus.start"
                                             : (paused ? "desktop-widgets.cards.focus.resume"
                                                       : "desktop-widgets.cards.focus.pause")
        ),
        [this] { m_timer.apply(focusPress(m_timer.state(), m_length)); }
    );
  }

  Color FocusCard::glowUnder(const Label& text, float size, float y, float line) const {
    // The digits themselves, not their line box: Inter's capitals are 0.73 of the size.
    const float width = text.width() / px(1.0F);
    const float caps = 0.73F * size * text.height() / px(line);
    Color glow = kAmber;
    glow.a = focusGlowUnder(kFocusCentre - width * 0.5F, y + (line - caps) * 0.5F, width, caps);
    return glow;
  }

  void FocusCard::presentTicks() {
    const bool idle = m_card.phase == FocusPhase::Idle;
    for (int i = 0; i < kFocusTicks; ++i) {
      const bool lit = i < m_card.lit;
      const float to = lit ? kTickLitTo : kTickTo;
      const float middle = (kTickFrom + to) * 0.5F;
      const float angle = static_cast<float>(i) * 2.0F * std::numbers::pi_v<float> / kFocusTicks;
      const float width = px(kTickWidth);
      // The round caps reach half a width past each end.
      const float height = px(to - kTickFrom + kTickWidth);
      Color color = white(idle ? 0.5F : (lit ? 0.95F : 0.32F));
      if (lit && i == m_card.lit - 1) {
        color = kAmber;
        color.a = 0.95F;
      }
      Box& tick = *m_ticks[static_cast<std::size_t>(i)];
      tick.setSize(width, height);
      tick.setRadius(width * 0.5F);
      tick.setFill(color);
      tick.setPosition(
          px(kFocusCentre + std::sin(angle) * middle) - width * 0.5F,
          px(kFocusCentre - std::cos(angle) * middle) - height * 0.5F
      );
      tick.setRotation(angle);
    }
  }

  void FocusCard::presentGlow(Renderer& renderer) {
    m_glow->setVisible(m_card.lit > 0);
    m_glow->setSize(px(kSide), px(kSide));
    m_glow->setRadius(cornerRadius());
    if (m_card.lit == 0 || m_card.lit == m_glowTick) {
      return;
    }
    // Soft enough to be painted small, here: it is in place in the same frame as its tick.
    const Raster raster = paintFocusGlow(m_card.lit - 1);
    m_glow->setSourceRaw(
        renderer, raster.rgba.data(), raster.rgba.size(), raster.width, raster.height, raster.width * 4,
        PixmapFormat::RGBA
    );
    m_glowTick = m_card.lit;
  }

  void FocusCard::presentSymbol(Renderer& renderer) {
    const MediaGlyph glyph = m_card.phase == FocusPhase::Running ? MediaGlyph::Pause : MediaGlyph::Play;
    const float pixelsPerUnit = px(1.0F) * renderer.renderScale();
    m_symbol->setSize(px(kSymbol), px(kSymbol));
    m_symbol->setPosition(std::round(px(kFocusCentre - kSymbol * 0.5F)), std::round(px(kSymbolY)));
    if (m_glyph == glyph && m_glyphScale == pixelsPerUnit) {
      return;
    }
    const Raster raster = paintMediaGlyph(glyph, kSymbol, pixelsPerUnit, false);
    m_symbol->setSourceRaw(
        renderer, raster.rgba.data(), raster.rgba.size(), raster.width, raster.height, raster.width * 4,
        PixmapFormat::RGBA
    );
    m_glyph = glyph;
    m_glyphScale = pixelsPerUnit;
  }

} // namespace desktop_cards
