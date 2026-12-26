#pragma once

#include "render/core/render_styles.h"
#include "render/scene/node.h"

class RectNode : public Node {
public:
  RectNode() : Node(NodeType::Rect) { setSelfMayCoverOpaque(materialMayCoverOpaque()); }

  [[nodiscard]] const RoundedRectStyle& style() const noexcept { return m_style; }
  // Keep this predicate identical to the static material conditions in coversOpaque.
  [[nodiscard]] static bool materialMayCoverOpaque(const RoundedRectStyle& style) noexcept {
    return style.fillMode == FillMode::Solid && !(style.fill.a < 1.0F) && !style.invertFill
        && style.outerShadow == OuterShadow::None && !style.shadowExclusion
        && style.logicalInset == RectInsets{} && style.corners == CornerShapes{};
  }
  [[nodiscard]] bool materialMayCoverOpaque() const noexcept { return materialMayCoverOpaque(m_style); }


  void setStyle(const RoundedRectStyle& style) {
    if (m_style == style) {
      return;
    }
    const bool eligibilityChanged = materialMayCoverOpaque() != materialMayCoverOpaque(style);
    m_style = style;
    if (eligibilityChanged) {
      setSelfMayCoverOpaque(materialMayCoverOpaque());
    }
    markPaintDirty();
  }

private:
  RoundedRectStyle m_style;
};
