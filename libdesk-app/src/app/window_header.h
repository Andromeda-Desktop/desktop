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

  // A title slot (the Files path) takes the room the accessory leaves. The slot may ask for up to half the row before
  // the accessory folds to its minimum; when that leaves the slot under slotMin, the accessory drops to `floor` (its last
  // button), so the slot never disappears.
  constexpr float slotAccessoryWidth(float available, float slotNatural, float slotMin, float accessoryMin,
                                     float accessoryMax, float floor) {
    const float room = std::max(0.0F, available);
    const float want = std::max(std::min(slotNatural, room * 0.5F), std::min(slotMin, room));
    const float accessory = std::clamp(room - want, std::min(accessoryMin, accessoryMax), accessoryMax);
    return room - accessory < slotMin ? std::min(floor, std::max(0.0F, room - slotMin)) : accessory;
  }
}
