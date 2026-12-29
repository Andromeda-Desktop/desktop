#include "shell/desktop/cards/text_card.h"

#include "i18n/i18n.h"
#include "shell/desktop/cards/card_color.h"
#include "ui/controls/label.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace desktop_cards {

  using desktop_widgets::WidgetSize;

  TextCard::TextCard(WidgetSize size, TextCardOptions options) : WidgetCard(size), m_options(std::move(options)) {}

  void TextCard::build(Node& content) {
    setGlassInks({{.ink = white(kInkSecondary)}});
    m_title = addText(content);
    m_text = addText(content);
  }

  bool TextCard::sync() {
    if (std::exchange(m_synced, true)) {
      return false;
    }
    if (sampled()) {
      m_options = {
          .title = i18n::tr("desktop-widgets.edit.sample.text-title"), .text = i18n::tr("desktop-widgets.edit.sample.text")
      };
    }
    return true;
  }

  void TextCard::present(Renderer& renderer) {
    const CardUnits units = cardUnits(size());
    const float left = size() == WidgetSize::Small ? 16.0F : 20.0F;
    const float width = units.width - 2.0F * left;
    const float bottom = units.height - 16.0F;
    const auto fill = [&](Label& label, CardText style, const std::string& words, float y, float ink) {
      text(label, renderer, style, words, left, y, width, ink);
      if (words.empty()) {
        return y;
      }
      const float line = std::max(1.0F, label.height() / px(1.0F));
      const float top = label.y();
      label.setMaxLines(std::max(1, static_cast<int>((bottom - y) / line)));
      label.measure(renderer);
      label.setPosition(label.x(), top);
      return y + label.height() / px(1.0F) + 6.0F;
    };
    const float after = fill(
        *m_title, size() == WidgetSize::Small ? CardText::Lead : CardText::TrackLarge, m_options.title, 16.0F, kInk
    );
    fill(*m_text, CardText::Body, after < bottom - 12.0F ? m_options.text : std::string{}, after, kInkSecondary);
  }

} // namespace desktop_cards
