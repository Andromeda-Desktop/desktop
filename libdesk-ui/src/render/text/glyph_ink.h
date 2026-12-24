#pragma once

#include <optional>

// Where a symbol of our own set is drawn inside its square: the renderer measures such a symbol as the whole square
// (it centres on its drawing grid), so a row that spaces its symbols by what is seen asks here.
namespace glyph_ink {

  struct Sides {
    float left = 0.0F;  // of the drawn part, in ems from the square's left edge
    float right = 1.0F;
  };

  // Nothing for a glyph of the icon font, whose metrics already are the drawn part. Main thread.
  [[nodiscard]] std::optional<Sides> symbolSides(char32_t codepoint);

} // namespace glyph_ink
