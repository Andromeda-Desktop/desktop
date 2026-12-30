#include "shell/bar/widgets/control_center_widget.h"

#include "render/scene/input_area.h"
#include "render/scene/node.h"
#include "tokens/bar.h"
#include "ui/builders.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <memory>

ControlCenterWidget::ControlCenterWidget(wl_output* /*output*/, Options options)
    : m_barGlyphId(std::move(options.glyph)),
      m_customImage(widget_custom_image::fromConfig(options.customImage, options.customImageColorize)),
      m_cellSize(options.cellSize) {}

void ControlCenterWidget::create() {
  auto area = ui::inputArea({});

  if (m_customImage.enabled()) {
    area->addChild(ui::image({.out = &m_image, .fit = ImageFit::Contain}));
  } else {
    area->addChild(
        ui::glyph({
            .out = &m_glyph,
            .glyph = m_barGlyphId,
            .glyphSize = Tokens::componentBarIcon * m_contentScale,
            .color = widgetIconColorOr(colorSpecFromRole(ColorRole::Label1)),
        })
    );
  }

  setRoot(std::move(area));
}

void ControlCenterWidget::doLayout(Renderer& renderer, float /*containerWidth*/, float /*containerHeight*/) {
  auto* node = root();
  if (node == nullptr) {
    return;
  }

  if (m_image != nullptr) {
    widget_custom_image::sync(
        *m_image, renderer, m_customImage, m_contentScale, widgetIconColorOr(colorSpecFromRole(ColorRole::Label1))
    );
    node->setSize(m_image->width(), m_image->height());
  } else if (m_glyph != nullptr) {
    m_glyph->setGlyphSize(Tokens::componentBarIcon * m_contentScale);
    m_glyph->setColor(widgetIconColorOr(colorSpecFromRole(ColorRole::Label1)));
    m_glyph->measure(renderer);
    node->setSize(m_glyph->width(), m_glyph->height());
  }
  const float cell = std::max({static_cast<float>(m_cellSize) * m_contentScale, node->width(), node->height()});
  Node* content = m_image != nullptr ? static_cast<Node*>(m_image) : static_cast<Node*>(m_glyph);
  if (content != nullptr) {
    content->setPosition((cell - content->width()) * 0.5F, (cell - content->height()) * 0.5F);
  }
  node->setSize(cell, cell);
}

