#pragma once

#include "render/core/color.h"

#include <string>

namespace settings {

  // What the screen shows. Closed is a laptop whose lid is shut; a monitor draws it as Off.
  enum class DisplayModelScreen : unsigned char { Lit, Off, Striped, Closed };

  // The frame round the screen, in canvas units; the wallpaper fills what is inside.
  inline constexpr float kDisplayModelBezel = 3.0F;
  inline constexpr float kDisplayModelRound = 5.0F;
  // The most a stand or a deck hangs below the screen.
  inline constexpr float kDisplayModelStand = 13.0F;

  // A flat monitor or laptop seen from the front. All lengths are canvas units; the face is the display's rect.
  struct DisplayModelSpec {
    bool laptop = false;
    float x = 0.0F;
    float y = 0.0F;
    float w = 0.0F;
    float h = 0.0F;
    DisplayModelScreen screen = DisplayModelScreen::Lit;
    bool selected = false;
    bool hovered = false;    // a faint ring, so the pointer shows which model it is over
    float ringOffset = 0.0F; // the selection ring's distance outside the face
    float ringWidth = 2.0F;
    Color accent;
    Color stand; // of the neck, the foot and the deck
  };

  // The model's bounds in canvas units and an SVG document whose viewBox is those bounds. The bounds depend on the
  // geometry only, not on selected or hovered, so one image size holds every state of a model.
  struct DisplayModelArt {
    float x = 0.0F;
    float y = 0.0F;
    float w = 0.0F;
    float h = 0.0F;
    std::string svg;
  };

  [[nodiscard]] DisplayModelArt displayModelArt(const DisplayModelSpec& spec);

} // namespace settings
