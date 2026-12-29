#include "shell/desktop/cards/quick_card.h"

#include "config/config_service.h"
#include "i18n/i18n.h"
#include "render/core/renderer.h"
#include "shell/shortcuts/shortcut_registry.h"
#include "shell/desktop/cards/card_color.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/glyph.h"
#include "ui/style.h"

#include <cmath>
#include <utility>

namespace desktop_cards {

  namespace {

    constexpr float kSide = 72.0F;
    constexpr float kSymbol = 24.0F;
    // A button that is on: a white face under a dark symbol.
    constexpr float kOnFill = 0.88F;
    constexpr float kOnInk = 0.86F;

    // The face of an id that has no button now: its name, when the catalog knows it, and why.
    QuickFace missingFace(const std::string& action) {
      QuickFace face{
          .glyph = "help-circle",
          .label = action,
          .reason = i18n::tr("control-center.shortcuts.unavailable.unknown"),
      };
      for (const ShortcutRegistry::CatalogEntry& entry : ShortcutRegistry::catalog()) {
        if (entry.type == action) {
          face.label = entry.literalLabel ? entry.labelKey : i18n::tr(entry.labelKey);
          face.reason = i18n::tr("control-center.shortcuts.unavailable.turned-off");
        }
      }
      return face;
    }

  } // namespace

  QuickCard::QuickCard(std::string action, std::unique_ptr<Shortcut> shortcut, const ConfigService* config)
      : WidgetCard(desktop_widgets::WidgetSize::Mini), m_action(std::move(action)), m_shortcut(std::move(shortcut)),
        m_config(config) {}

  QuickCard::~QuickCard() = default;

  float QuickCard::cornerRadius() const { return Style::pillRadius(px(kSide), px(kSide)); }

  void QuickCard::build(Node& content) {
    m_fill = static_cast<Box*>(content.addChild(ui::box({})));
    m_fill->setHitTestVisible(false);
    m_symbol = static_cast<Glyph*>(content.addChild(std::make_unique<Glyph>()));
    m_symbol->setHitTestVisible(false);
  }

  bool QuickCard::sync() {
    const bool turnedOff = m_config != nullptr && !ShortcutRegistry::isAvailable(m_action, m_config->config());
    QuickFace face = m_shortcut != nullptr && !turnedOff ? quickFace(*m_shortcut) : missingFace(m_action);
    if (sampled()) {
      const bool known = m_shortcut != nullptr && !face.glyph.empty();
      face = QuickFace{
          .toggle = true, .on = true, .available = true, .glyph = known ? face.glyph : "wifi", .label = face.label
      };
    }
    const bool changed = !m_synced || face != m_face;
    m_face = std::move(face);
    m_synced = true;
    return changed;
  }

  std::string QuickCard::name() const {
    if (!m_face.available) {
      const std::string reason = m_face.reason.empty()
          ? i18n::tr("control-center.shortcuts.unavailable.not-supported")
          : m_face.reason;
      return i18n::tr("desktop-widgets.cards.quick.unavailable", "label", m_face.label, "reason", reason);
    }
    if (!m_face.toggle) {
      return m_face.label;
    }
    return i18n::tr(
        m_face.on ? "desktop-widgets.cards.quick.on" : "desktop-widgets.cards.quick.off", "label", m_face.label
    );
  }

  void QuickCard::press() {
    if (m_face.available) {
      m_shortcut->onClick();
      // Not every shortcut's state has a service that reports the change.
      requestUpdate();
    }
  }

  std::optional<DesktopWidget::MenuAction> QuickCard::menuAction() {
    if (m_shortcut == nullptr || !m_face.available) {
      return std::nullopt;
    }
    return MenuAction{
        .label = i18n::tr("desktop-widgets.menu.more", "label", m_face.label),
        .run = [this] {
          m_shortcut->onRightClick();
          requestUpdate();
        }
    };
  }

  void QuickCard::present(Renderer& renderer) {
    m_fill->setVisible(m_face.on);
    m_fill->setSize(px(kSide), px(kSide));
    m_fill->setRadius(cornerRadius());
    m_fill->setFill(white(kOnFill));

    setOutlineGlyph(*m_symbol, m_face.glyph);
    m_symbol->setGlyphSize(px(kSymbol));
    const float ink = m_face.available ? kInk : kInk * Style::enabledOpacity(false);
    m_symbol->setColor(m_face.on ? Color{0.0F, 0.0F, 0.0F, kOnInk} : white(ink));
    m_symbol->measure(renderer);
    m_symbol->setPosition(
        std::round((px(kSide) - m_symbol->width()) * 0.5F), std::round((px(kSide) - m_symbol->height()) * 0.5F)
    );

    // The white face needs no dark under it.
    setGlassInks(m_face.on ? std::vector<CardInk>{} : std::vector<CardInk>{{.ink = white(kInk)}});

    setCardAction(
        name(), [this] { press(); },
        [this](float steps) {
          const int direction = quickScrollDirection(steps);
          if (m_face.available && direction != 0) {
            m_shortcut->onScroll(direction);
            requestUpdate();
          }
        }
    );
  }

} // namespace desktop_cards
