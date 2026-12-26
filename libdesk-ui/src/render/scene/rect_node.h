#pragma once

#include "render/core/render_styles.h"
#include "render/scene/node.h"

#include <span>

class RectNode : public Node {
public:
  RectNode() : Node(NodeType::Rect) {}

  [[nodiscard]] const RoundedRectStyle& style() const noexcept { return m_style; }

  void setStyle(const RoundedRectStyle& style) {
    if (m_style == style) {
      return;
    }
    m_style = style;
    markPaintDirty();
  }

  // As setStyle, for a change whose pixels differ only inside `changed` (node coordinates): a large rect whose hole
  // moves redraws the strips that it uncovered and covered, not all of itself.
  void setStyle(const RoundedRectStyle& style, std::span<const DamageRect> changed) {
    if (m_style == style) {
      return;
    }
    m_style = style;
    for (const DamageRect& rect : changed) {
      markPaintDirty(rect);
    }
  }

private:
  RoundedRectStyle m_style;
};
