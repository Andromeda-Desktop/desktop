#include "shell/bar/widgets/shelf_widget.h"

#include "i18n/i18n.h"
#include "render/scene/input_area.h"
#include "shelf/shelf_store.h"
#include "tokens/bar.h"
#include "ui/builders.h"
#include "ui/controls/count_badge.h"
#include "ui/controls/glyph.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <utility>

namespace {
  // Smaller than the dock's 16 badge: on a 16 symbol that one would cover it.
  const float& kCountHeight = Tokens::sizeSymbolInline;
  constexpr float kCountText = 8.0F;
} // namespace

ShelfWidget::ShelfWidget(const shelf::Store* store, Options options)
    : m_store(store), m_glyphName(std::move(options.glyph)) {}

void ShelfWidget::create() {
  auto area = ui::inputArea({});
  m_area = area.get();
  area->addChild(
      ui::glyph({
          .out = &m_glyph,
          .glyph = m_glyphName,
          .glyphSize = Tokens::componentBarIcon * m_contentScale,
          .color = widgetIconColorOr(colorSpecFromRole(ColorRole::Label1)),
      })
  );
  auto badge = ui::box({.out = &m_badge, .fill = colorSpecFromRole(ColorRole::Accent), .visible = false});
  badge->addChild(
      ui::label({
          .out = &m_count,
          .fontSize = kCountText * m_contentScale,
          .fontWeight = FontWeight::Bold,
          .color = colorSpecFromRole(ColorRole::OnAccent),
      })
  );
  area->addChild(std::move(badge));
  setRoot(std::move(area));
}

ColorSpec ShelfWidget::glyphColor() const {
  return m_dropHover ? colorSpecFromRole(ColorRole::Accent) : widgetIconColorOr(colorSpecFromRole(ColorRole::Label1));
}

void ShelfWidget::setDropHover(bool hover) {
  if (hover == m_dropHover) {
    return;
  }
  m_dropHover = hover;
  if (m_glyph != nullptr) {
    m_glyph->setColor(glyphColor());
    requestRedraw();
  }
}

void ShelfWidget::doLayout(Renderer& renderer, float /*containerWidth*/, float /*containerHeight*/) {
  if (m_glyph == nullptr || root() == nullptr) {
    return;
  }
  m_glyph->setGlyphSize(Tokens::componentBarIcon * m_contentScale);
  m_glyph->setColor(glyphColor());
  m_glyph->measure(renderer);
  root()->setSize(m_glyph->width(), m_glyph->height());
  syncCount(renderer);
}

void ShelfWidget::doUpdate(Renderer& renderer) {
  if (m_store != nullptr && m_store->files().entries().size() != m_held) {
    syncCount(renderer);
    requestRedraw();
  }
}

// Inside the symbol box, top right, like the bell's: the count never changes the widget's width.
void ShelfWidget::syncCount(Renderer& renderer) {
  m_held = m_store != nullptr ? m_store->files().entries().size() : 0;
  if (m_badge == nullptr || m_count == nullptr || m_glyph == nullptr) {
    return;
  }
  m_badge->setVisible(m_held > 0);
  if (m_held > 0) {
    const float height = kCountHeight * m_contentScale;
    const float width = count_badge::layout(renderer, *m_badge, *m_count, m_held, height, 0.5F * m_contentScale);
    m_badge->setPosition(m_glyph->x() + std::max(0.0F, m_glyph->width() - width), m_glyph->y());
  }
  if (m_area != nullptr) {
    m_area->setTooltip(
        m_held == 0 ? i18n::tr("shelf.title")
                    : i18n::tr("shelf.title") + " · " + i18n::trp("shelf.items", static_cast<long>(m_held))
    );
  }
}
