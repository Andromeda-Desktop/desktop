#pragma once

#include <algorithm>

namespace window_header {
  struct Vertical {
    float height;
    float top;
  };

  constexpr Vertical vertical(float row, float topInset, float scale) {
    return {(row + topInset) * scale, topInset * scale};
  }

  // Host controls stay at the window edge as a docked sidebar slides past them.
  constexpr float leadingPadding(float inset, float sidebarWidth, float padding) {
    return std::max(padding, inset - sidebarWidth);
  }

  constexpr float accessoryWidth(float available, float natural, float titleMin, float accessoryMin,
                                 float keep, float floor) {
    const float room = available - natural;
    const float spare = available - std::min(natural, titleMin);
    if (room >= std::max(keep, accessoryMin)) {
      return room;
    }
    const float lower = spare >= keep ? keep : floor;
    return std::clamp(spare, lower, std::max(accessoryMin, lower));
  }
}
