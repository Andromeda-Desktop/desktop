#pragma once

#include "ui/controls/button.h"
#include "ui/palette.h"

namespace viewer {

  // A button that floats over a photo or a page: its own thick tint keeps the label readable on any picture.
  [[nodiscard]] inline Button::ButtonPalette photoButtonPalette() {
    constexpr float kWash = 0.08F; // rulebook 9.5
    Button::ButtonPalette palette = Button::defaultPalette(ButtonVariant::Default);
    palette.normal.bg = colorSpecFromRole(ColorRole::TintThick);
    palette.hover.bg = palette.pressed.bg = palette.normal.bg;
    palette.hover.wash = palette.pressed.wash = isLightPalette() ? -kWash : kWash;
    return palette;
  }

} // namespace viewer
