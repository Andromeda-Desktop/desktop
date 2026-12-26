#pragma once

namespace andromeda {

  // Frames a second a limit may ask for. Slower than this, a game no longer reacts.
  inline constexpr double kLeastFrameLimit = 10.0;
  inline constexpr double kMostFrameLimit = 1000.0;

} // namespace andromeda
