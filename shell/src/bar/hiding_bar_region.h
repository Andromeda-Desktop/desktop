#pragma once

#include "util/chrome_hiding.h"
#include "wayland/surface.h"

#include <algorithm>
#include <cmath>
#include <string_view>

// How deep in from the screen's edge a hidden piece of a bar still hears the pointer.
inline constexpr int kHiddenBarStrip = 3;

// Where one piece of a bar that hides takes the pointer, `start` to `start + extent` along the bar: from the screen's
// edge to the inner side of the piece at rest while it is shown (`open`), else in a strip on the edge. The room for the
// shadow past the piece is not the bar's: a dock stands right there, under the bar's surface.
[[nodiscard]] inline InputRect hidingBarPieceRegion(
    std::string_view position, const shell::ChromeRect& rest, bool open, int start, int extent, int surfW, int surfH
) {
  const bool vertical = position == "left" || position == "right";
  const int surface = vertical ? surfW : surfH;
  const float inner = position == "left" ? rest.x + rest.width
      : position == "right"              ? static_cast<float>(surfW) - rest.x
      : position == "bottom"             ? static_cast<float>(surfH) - rest.y
                                         : rest.y + rest.height;
  const int depth = std::clamp(open ? static_cast<int>(std::ceil(inner)) : kHiddenBarStrip, 0, surface);
  if (vertical) {
    return {position == "left" ? 0 : surfW - depth, start, depth, extent};
  }
  return {start, position == "bottom" ? surfH - depth : 0, extent, depth};
}
