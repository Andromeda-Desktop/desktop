#pragma once

#include <optional>

namespace andromeda {

  enum class ScrollingDirection {
    Horizontal,
    Vertical,
  };

  enum class MasterPosition {
    Left,
    Right,
    Center,
  };

  enum class CenterFocusedColumn {
    Never,
    Always,
    OnOverflow,
  };

  struct LayoutStruts {
    int left = 0;
    int right = 0;
    int top = 0;
    int bottom = 0;
    bool operator==(const LayoutStruts&) const = default;
  };

  struct LayoutStrutOverrides {
    std::optional<int> left;
    std::optional<int> right;
    std::optional<int> top;
    std::optional<int> bottom;
    bool operator==(const LayoutStrutOverrides&) const = default;
  };

  // Widest a scrolling column may span, in viewports. A constant rather than unbounded so one column cannot ask a
  // client for an unreasonably huge buffer. Config and keybinds accept up to this; each layout clamps to what it
  // realizes through Layout::maxExtentFraction, so shared presets stay usable in every layout.
  constexpr double kMaxWideFraction = 4.0;

} // namespace andromeda
