#include "compositors/display_layout.h"

#include <algorithm>
#include <cmath>

namespace display_layout {

  const OutputMode* findMode(const OutputHead& head, const zwlr_output_mode_v1* handle) {
    const auto it = std::ranges::find(head.modes, handle, &OutputMode::handle);
    return it != head.modes.end() ? &*it : nullptr;
  }

  const OutputMode* defaultMode(const OutputHead& head) {
    if (head.modes.empty()) {
      return nullptr;
    }
    const auto preferred = std::ranges::find_if(head.modes, &OutputMode::preferred);
    const OutputMode* base = preferred != head.modes.end() ? &*preferred : &head.modes.front();
    const OutputMode* best = base;
    for (const OutputMode& mode : head.modes) {
      if (mode.width == base->width && mode.height == base->height && mode.refreshMhz > best->refreshMhz) {
        best = &mode;
      }
    }
    return best;
  }

  const OutputMode* effectiveMode(const OutputHead& head, const OutputHeadConfig& config) {
    if (const OutputMode* active = findMode(head, config.mode)) {
      return active;
    }
    return defaultMode(head);
  }

  std::pair<int, int> displayLogicalSize(const OutputHead& head, const OutputHeadConfig& config) {
    const OutputMode* mode = findMode(head, config.mode);
    if (mode == nullptr || config.scale <= 0.0) {
      return {0, 0};
    }
    const int w = static_cast<int>(std::lround(mode->width / config.scale));
    const int h = static_cast<int>(std::lround(mode->height / config.scale));
    // Odd wl_output_transform values rotate by 90 or 270 degrees.
    return config.transform % 2 == 1 ? std::pair{h, w} : std::pair{w, h};
  }

  std::pair<int, int> effectiveDisplayLogicalSize(const OutputHead& head, const OutputHeadConfig& config) {
    const OutputMode* mode = effectiveMode(head, config);
    if (mode == nullptr) {
      return {0, 0};
    }
    const double s = config.scale > 0.0 ? config.scale : 1.0;
    const int w = static_cast<int>(std::lround(mode->width / s));
    const int h = static_cast<int>(std::lround(mode->height / s));
    return config.transform % 2 == 1 ? std::pair{h, w} : std::pair{w, h};
  }

  std::pair<int, int> displayPlacementPosition(
      const OutputHeadConfig& anchor, std::pair<int, int> anchorSize, std::pair<int, int> size,
      DisplayPlacement placement
  ) {
    switch (placement) {
    case DisplayPlacement::RightOf:
      return {anchor.x + anchorSize.first, anchor.y};
    case DisplayPlacement::LeftOf:
      return {anchor.x - size.first, anchor.y};
    case DisplayPlacement::Above:
      return {anchor.x, anchor.y - size.second};
    case DisplayPlacement::Below:
      return {anchor.x, anchor.y + anchorSize.second};
    }
    return {anchor.x, anchor.y};
  }

} // namespace display_layout
