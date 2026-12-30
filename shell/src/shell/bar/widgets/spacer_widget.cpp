#include "shell/bar/widgets/spacer_widget.h"

#include "ui/controls/box.h"
#include "render/scene/node.h"
#include "ui/builders.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "tokens/island.h"

#include <cmath>

SpacerWidget::SpacerWidget(bool verticalBar, Options options)
    : m_fixedLength(static_cast<float>(options.length)), m_lead(options.lead),
      m_islandBreak(options.islandBreak || options.clockRoom), m_clockRoom(options.clockRoom), m_drawLine(options.line),
      m_verticalBar(verticalBar) {}

void SpacerWidget::create() {
  auto spacer = ui::node({});
  spacer->setSize(0.0F, 0.0F);
  spacer->setHitTestVisible(false);
  if (m_drawLine) {
    spacer->addChild(ui::box({.out = &m_line, .fill = colorSpecFromRole(ColorRole::Label3)}));
  }
  setRoot(std::move(spacer));
}

bool SpacerWidget::setBreakExtent(float extent) noexcept {
  if (m_breakExtent == extent) {
    return false;
  }
  m_breakExtent = extent;
  return true;
}

void SpacerWidget::doLayout(Renderer& /*renderer*/, float /*containerWidth*/, float /*containerHeight*/) {
  if (root() != nullptr && m_islandBreak) {
    root()->setVisible(m_breakExtent > 0.0F);
    root()->setSize(m_verticalBar ? 0.0F : m_breakExtent, m_verticalBar ? m_breakExtent : 0.0F);
  } else if (root() != nullptr && m_line != nullptr) {
    const float along = Tokens::componentIslandDividerHeight * m_contentScale;
    m_line->setSize(m_verticalBar ? along : 1.0F, m_verticalBar ? 1.0F : along);
    const float lead = std::round(m_lead * m_contentScale);
    m_line->setPosition(m_verticalBar ? 0.0F : lead, m_verticalBar ? lead : 0.0F);
    root()->setSize(m_line->width() + (m_verticalBar ? 0.0F : lead), m_line->height() + (m_verticalBar ? lead : 0.0F));
  } else if (root() != nullptr) {
    const float length = m_fixedLength * m_contentScale;
    root()->setSize(m_verticalBar ? 0.0F : length, m_verticalBar ? length : 0.0F);
  }
}
