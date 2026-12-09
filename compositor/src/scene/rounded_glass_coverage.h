#pragma once

#include <algorithm>
#include <cmath>

namespace andromeda {

  // Emit the fully-covered interior in logical pixel bands. A circle with the shader's effective
  // radius is inside its superellipse; an extra logical pixel leaves the antialiased edge to blend.
  // The calculation is clipped before rasterising and visits only the rounded ends row by row.
  template <typename Rect, typename Bounds, typename Emit>
  void roundedGlassInterior(const Rect& rect, double radius, double smoothing, float opacity, const Bounds& clip,
                            Emit emit) {
    if (opacity < 1.0F || rect.width <= 0.0 || rect.height <= 0.0 || clip.width <= 0 || clip.height <= 0) {
      return;
    }
    constexpr double guard = 1.0;
    const double half = 0.5 * std::min(rect.width, rect.height);
    const double effectiveRadius = std::clamp(radius * (1.0 + 0.88 * smoothing), 0.0, half);
    const double left = rect.x + guard;
    const double right = rect.x + rect.width - guard;
    const double top = rect.y + guard;
    const double bottom = rect.y + rect.height - guard;
    const double r = std::max(0.0, effectiveRadius - guard);
    const int first = std::max(clip.y, static_cast<int>(std::ceil(top)));
    const int last = std::min(clip.y + clip.height, static_cast<int>(std::floor(bottom)));
    const int flatStart = static_cast<int>(std::ceil(top + r));
    const int flatEnd = static_cast<int>(std::floor(bottom - r));
    for (int y = first; y < last;) {
      const bool flat = y >= flatStart && y < flatEnd;
      const int next = flat ? std::min(flatEnd, last) : y + 1;
      // For a corner row, use the side nearest the edge so the *whole* emitted pixel is inside.
      const double q = std::max(0.0, r - std::min(y - top, bottom - next));
      const double inset = q == 0.0 ? 0.0 : r - std::sqrt(std::max(0.0, r * r - q * q));
      const int x0 = std::max(clip.x, static_cast<int>(std::ceil(left + inset)));
      const int x1 = std::min(clip.x + clip.width, static_cast<int>(std::floor(right - inset)));
      if (x1 > x0) {
        emit(x0, y, x1 - x0, next - y);
      }
      y = next;
    }
  }

} // namespace andromeda
