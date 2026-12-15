#pragma once

#include "ui/controls/flex.h"
#include "ui/contrast.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <array>

[[nodiscard]] inline glass::Material fixedPanelGlass() {
  auto material = Style::islandGlass();
  if (Style::glassStyle() == glass::Style::Liquid && !Style::reduceTransparency()) {
    const float gray = isLightPalette() ? 0.0F : 1.0F;
    const std::array backdrop{rgba(gray, gray, gray, 1.0F)};
    // Full density closes this fraction of the remaining transparency, leaving contrast for secondary labels.
    material.dense = tintForContrast(colorForRole(ColorRole::Label1), colorForRole(materialRole()), backdrop,
                                     material.dense, 7.0);
  }
  return material;
}

// A glass piece's own fill when the compositor draws no tint: the island glass, opaque under Reduce Transparency.
inline ColorSpec glassPieceFill(float opacity) {
  return colorSpecFromRole(materialRole(), Style::islandGlass().tint * opacity);
}

// Makes the node one glass piece of a panel that usesGlassPieces(): the compositor draws its glass; without a
// compositor tint the node paints the glass fill itself.
inline void styleGlassPiece(Flex& node, float radius, float scale, float opacity) {
  if (Style::compositorDrawsTint()) {
    node.setFill(clearColorSpec());
  } else {
    node.setFill(glassPieceFill(opacity));
    node.setBorder(colorSpecFromRole(ColorRole::GlassCardEdge), 0.5F * scale);
  }
  node.setRadius(radius);
  node.setGlassPiece(radius);
}
