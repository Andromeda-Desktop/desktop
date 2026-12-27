#pragma once

#include <algorithm>
#include <cstdint>

// How far the idle dim holds the displays. Two sources ask for it independently: the idle manager's Dim action
// (half) and presence sensing that finds nobody at the screen (deep, to the floor). The level is the deeper of the
// two, so one source releasing never undims while the other still holds.
namespace idle_dim {

  enum class Level : std::uint8_t { None, Half, Deep };

  inline constexpr float kFloor = 0.05F;

  struct Sources {
    bool idle = false;
    bool presence = false;

    [[nodiscard]] constexpr Level level() const noexcept {
      if (presence) {
        return Level::Deep;
      }
      return idle ? Level::Half : Level::None;
    }
  };

  // The brightness a display dimmed from `from` sits at for `level`; `minimum` is the user's minimum brightness.
  [[nodiscard]] constexpr float target(Level level, float from, float minimum) noexcept {
    switch (level) {
    case Level::None:
      return from;
    case Level::Half:
      return std::max({kFloor, minimum, from * 0.5F});
    case Level::Deep:
      return std::max(kFloor, minimum);
    }
    return from;
  }

} // namespace idle_dim
