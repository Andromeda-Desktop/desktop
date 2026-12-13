#pragma once

#include "render/core/color.h"

#include <string>

namespace settings {

  enum class DisplayModelScreen : unsigned char { Lit, Off, Striped };

  // A cartoon 3D monitor or laptop. All lengths are canvas units; the face is the display's rect on the canvas.
  struct DisplayModelSpec {
    bool laptop = false;
    float x = 0.0F;
    float y = 0.0F;
    float w = 0.0F;
    float h = 0.0F;
    float vpX = 0.0F; // the vanishing point of the floor
    float vpY = 0.0F;
    DisplayModelScreen screen = DisplayModelScreen::Lit;
    bool selected = false;
    float ringOffset = 0.0F; // the selection ring's distance outside the face
    float ringWidth = 2.0F;
    Color accent;
  };

  // The model's bounds in canvas units and an SVG document whose viewBox is those bounds.
  struct DisplayModelArt {
    float x = 0.0F;
    float y = 0.0F;
    float w = 0.0F;
    float h = 0.0F;
    std::string svg;
  };

  [[nodiscard]] DisplayModelArt displayModelArt(const DisplayModelSpec& spec);

  // The floor under the models: a gradient, a spotlight and a grid that meets at the vanishing point.
  [[nodiscard]] std::string displayFloorSvg(float width, float height, float vpX, float vpY, bool light);

} // namespace settings
