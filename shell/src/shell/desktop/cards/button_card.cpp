#include "shell/desktop/cards/button_card.h"

#include "core/log.h"
#include "core/process/process.h"
#include "i18n/i18n.h"
#include "shell/desktop/cards/card_color.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/glyph.h"
#include "ui/controls/label.h"
#include "ui/style.h"

#include <cmath>
#include <utility>

namespace desktop_cards {

  namespace {

    using desktop_widgets::WidgetSize;

    constexpr Logger kLog("desktop");
    constexpr float kMini = 72.0F;
    constexpr float kDisc = 64.0F;

  } // namespace

  ButtonCard::ButtonCard(WidgetSize size, ButtonCardOptions options)
      : WidgetCard(size), m_options(std::move(options)) {}

  float ButtonCard::cornerRadius() const {
    return size() == WidgetSize::Mini ? Style::pillRadius(px(kMini), px(kMini)) : WidgetCard::cornerRadius();
  }

  void ButtonCard::build(Node& content) {
    setGlassInks({{.ink = white(kInk)}});
    m_disc = static_cast<Box*>(content.addChild(ui::box({})));
    m_disc->setHitTestVisible(false);
    m_symbol = static_cast<Glyph*>(content.addChild(std::make_unique<Glyph>()));
    m_symbol->setHitTestVisible(false);
    m_label = addText(content);
    const std::string name =
        m_options.label.empty() ? i18n::tr("desktop-widgets.gallery.names.button") : m_options.label;
    setCardAction(name, [command = m_options.command] {
      if (!command.empty() && !process::runShell(command)) {
        kLog.warn("failed to launch command");
      }
    });
  }

  bool ButtonCard::sync() { return !std::exchange(m_synced, true); }

  void ButtonCard::present(Renderer& renderer) {
    const CardUnits units = cardUnits(size());
    const bool mini = size() == WidgetSize::Mini;
    const bool medium = size() == WidgetSize::Medium;
    const bool named = !mini && !m_options.label.empty();
    const float discX = medium && named ? 24.0F : (units.width - kDisc) * 0.5F;
    const float discY = named && !medium ? 28.0F : (units.height - kDisc) * 0.5F;
    m_disc->setVisible(!mini);
    m_disc->setPosition(std::round(px(discX)), std::round(px(discY)));
    m_disc->setSize(px(kDisc), px(kDisc));
    m_disc->setRadius(Style::pillRadius(px(kDisc), px(kDisc)));
    m_disc->setFill(white(0.16F));

    setOutlineGlyph(*m_symbol, m_options.glyph.empty() ? "player-play" : m_options.glyph);
    m_symbol->setGlyphSize(px(mini ? 24.0F : 32.0F));
    m_symbol->setColor(white(kInk));
    m_symbol->measure(renderer);
    m_symbol->setPosition(
        std::round(px(discX + kDisc * 0.5F) - m_symbol->width() * 0.5F),
        std::round(px(discY + kDisc * 0.5F) - m_symbol->height() * 0.5F)
    );
    if (medium) {
      text(*m_label, renderer, CardText::Title, named ? m_options.label : "", 108.0F, 69.0F, 208.0F);
    } else {
      textCentred(*m_label, renderer, CardText::Track, named ? m_options.label : "", 80.0F, 110.0F, 136.0F);
    }
  }

} // namespace desktop_cards
