#pragma once

#include "render/scene/node.h"
#include "ui/palette.h"

namespace Style {
  [[nodiscard]] float glassInkOpacity(float strength) noexcept;
}

template <typename Ink>
void applyInkShadow(Ink& ink, const Node& owner, const std::optional<ColorSpec>& shadow, float x, float y) {
  if (shadow) {
    ink.setShadow(resolveColorSpec(*shadow, &owner), x, y);
  } else if (owner.paletteTone() == PaletteTone::Glass) {
    const float opacity = Style::glassInkOpacity(owner.haloStrength().value_or(0.4F));
    ink.setShadow(rgba(0.0F, 0.0F, 0.0F, opacity * ink.color().a), 0.0F, 0.0F, glass::kHaloRadius * ink.fontSize());
  } else {
    ink.clearShadow();
  }
}
