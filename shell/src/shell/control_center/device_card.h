#pragma once

#include "tokens/sheet.h"
#include "ui/style.h"

namespace control_center {

  // Multi-line cards follow the sheet's curvature. Compact buttons, sliders and
  // connectivity pills are separate shapes and stay fully round.
  inline float deviceCardRadius(float scale) {
    return Style::scaledRadius(Tokens::componentSheetRadius, scale);
  }

} // namespace control_center
