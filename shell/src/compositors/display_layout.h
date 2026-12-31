#pragma once

#include "compositors/output_management.h"

#include <cstdint>
#include <utility>

// Where displays stand beside each other in layout coordinates.
namespace display_layout {

  enum class DisplayPlacement : std::uint8_t {
    RightOf,
    LeftOf,
    Above,
    Below,
  };

  [[nodiscard]] const OutputMode* findMode(const OutputHead& head, const zwlr_output_mode_v1* handle);
  // Best fallback mode when a head has no active mode (for example while disabled).
  [[nodiscard]] const OutputMode* defaultMode(const OutputHead& head);
  [[nodiscard]] const OutputMode* effectiveMode(const OutputHead& head, const OutputHeadConfig& config);

  // Size in layout coordinates: mode size divided by scale, with width and height swapped for 90 and 270 degree
  // transforms.
  [[nodiscard]] std::pair<int, int> displayLogicalSize(const OutputHead& head, const OutputHeadConfig& config);

  // Like displayLogicalSize, falling back to the head's preferred/first mode and scale 1.0 when unset so a freshly
  // enabled or incomplete head still has a valid box on the canvas and placement controls.
  [[nodiscard]] std::pair<int, int> effectiveDisplayLogicalSize(const OutputHead& head, const OutputHeadConfig& config);

  // Top-left position that puts a display of `size` against the given edge of `anchor`, aligned to its top or left.
  [[nodiscard]] std::pair<int, int> displayPlacementPosition(
      const OutputHeadConfig& anchor, std::pair<int, int> anchorSize, std::pair<int, int> size,
      DisplayPlacement placement
  );

} // namespace display_layout
