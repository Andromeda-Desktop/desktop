#pragma once

#include <algorithm>

namespace popup_motion {

  struct Rect {
    float x, y, width, height;
  };

  struct Frame {
    Rect rect;
    float radius;
    float opacity;
  };

  // Map the material's clip with the same transform as the scene root, not the surface's unscaled buffer.
  [[nodiscard]] constexpr Frame glassFrame(Rect rect, float radius, float scale, float opacity, float x, float y) {
    return {{x + (rect.x - x) * scale, y + (rect.y - y) * scale, rect.width * scale, rect.height * scale},
            radius * scale, std::clamp(opacity, 0.0F, 1.0F)};
  }

} // namespace popup_motion
