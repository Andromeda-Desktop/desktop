#pragma once

#include <cstdint>
#include <optional>

namespace shell::panel_edge_placement {
  // Keep the same geometry on an unreserved output, but express a right-side
  // panel's position relative to the usable right edge. A left-side reservation
  // must not push a left-anchored margin (already in output coordinates) right.
  [[nodiscard]] constexpr std::optional<std::int32_t> rightMargin(
      std::int32_t outputWidth, std::int32_t surfaceX, std::int32_t surfaceWidth, std::int32_t panelX,
      std::int32_t panelWidth
  ) {
    if (outputWidth <= 0 || 2 * static_cast<std::int64_t>(panelX) + panelWidth <= outputWidth) {
      return std::nullopt;
    }
    // Surface bounds include shadows; a negative margin can be intentional.
    return outputWidth - surfaceX - surfaceWidth;
  }
} // namespace shell::panel_edge_placement
