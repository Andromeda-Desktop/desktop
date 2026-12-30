#include "shell/bar/widgets/on_screen_keyboard_widget.h"

#include "render/scene/input_area.h"
#include "tokens/bar.h"
#include "ui/builders.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <memory>
#include <utility>

OnScreenKeyboardWidget::OnScreenKeyboardWidget(std::function<State()> state, Options options)
    : m_state(std::move(state)), m_show(options.show), m_glyphId(std::move(options.glyph)),
      m_customImage(widget_custom_image::fromConfig(options.customImage, options.customImageColorize)) {}

void OnScreenKeyboardWidget::create() {
  auto area = ui::inputArea({});
  if (m_customImage.enabled()) {
    area->addChild(ui::image({.out = &m_image, .fit = ImageFit::Contain}));
  } else {
    area->addChild(
        ui::glyph({
            .out = &m_glyph,
            .glyph = m_glyphId,
            .glyphSize = Tokens::componentBarIcon * m_contentScale,
            .color = widgetIconColorOr(colorSpecFromRole(ColorRole::Label1)),
        })
    );
  }
  setRoot(std::move(area));
}

bool OnScreenKeyboardWidget::wanted() const {
  const State state = m_state();
  return state.enabled && (m_show == Show::Always || state.touchScreen);
}

void OnScreenKeyboardWidget::doUpdate(Renderer& /*renderer*/) {
  if (auto* node = root(); node != nullptr) {
    const bool shown = wanted();
    node->setVisible(shown);
    node->setParticipatesInLayout(shown);
  }
}

void OnScreenKeyboardWidget::doLayout(Renderer& renderer, float /*containerWidth*/, float /*containerHeight*/) {
  auto* node = root();
  if (node == nullptr) {
    return;
  }
  const ColorSpec color = widgetIconColorOr(colorSpecFromRole(ColorRole::Label1));
  if (m_image != nullptr) {
    widget_custom_image::sync(*m_image, renderer, m_customImage, m_contentScale, color);
    node->setSize(m_image->width(), m_image->height());
  } else if (m_glyph != nullptr) {
    m_glyph->setGlyphSize(Tokens::componentBarIcon * m_contentScale);
    m_glyph->setColor(color);
    m_glyph->measure(renderer);
    node->setSize(m_glyph->width(), m_glyph->height());
  }
}
