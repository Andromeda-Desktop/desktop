#pragma once

#include <algorithm>
#include <cmath>

// Where the pointer is on its way from a menu row to the submenu beside it. A hand moves there on a slant, across
// other rows, so the submenu stays while the pointer is inside the cone from the row to the submenu's near edge.
namespace menu_aim {

  struct Point {
    float x = 0.0F;
    float y = 0.0F;
  };

  struct Target {
    float left = 0.0F;
    float top = 0.0F;
    float right = 0.0F;
    float bottom = 0.0F;
  };

  [[nodiscard]] inline float distance(Point p, const Target& target) noexcept {
    return std::max({target.left - p.x, p.x - target.right, 0.0F});
  }

  // `from` is the last point on the row that opened the submenu; `slack` widens the cone on every side.
  [[nodiscard]] inline bool towards(Point from, Point p, const Target& target, float slack) noexcept {
    const float whole = distance(from, target);
    const float gone = whole - distance(p, target);
    if (whole <= 0.0F || gone < -slack) {
      return false;
    }
    const float t = std::clamp((gone + slack) / (whole + slack), 0.0F, 1.0F);
    const float up = std::min(target.top - slack, from.y - slack);
    const float down = std::max(target.bottom + slack, from.y + slack);
    return p.y >= std::lerp(from.y, up, t) && p.y <= std::lerp(from.y, down, t);
  }

} // namespace menu_aim
