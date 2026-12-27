#pragma once

#include "render/core/color.h"
#include "ui/palette.h"

// A text colour already mixed with the page's plane. The text roles are see-through, and letters that join (Devanagari,
// Arabic) overlap by a hair: drawn one by one, each joint would come out darker than the letters.
[[nodiscard]] inline Color solidText(ColorRole role) {
  const Color plane = resolveColorSpec(colorSpecFromRole(ColorRole::SolidRegular));
  const Color text = resolveColorSpec(colorSpecFromRole(role));
  return lerpColor(rgba(plane.r, plane.g, plane.b), rgba(text.r, text.g, text.b), text.a);
}
