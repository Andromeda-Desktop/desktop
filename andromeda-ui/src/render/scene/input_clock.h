#pragma once

#include <cstdint>

// The time of the pointer or touch event in delivery, ms on the window system's clock. A gesture measures its speed on
// it: events read late in one batch still carry the times at which the finger moved.
struct InputClock {
  static inline std::uint32_t now = 0;
};
