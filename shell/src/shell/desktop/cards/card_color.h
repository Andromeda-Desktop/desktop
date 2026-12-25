#pragma once

#include "render/core/color.h"

namespace desktop_cards {

  // The mockup's amber: what is about to happen or runs low.
  inline constexpr Color kAmber{1.0F, 184.0F / 255.0F, 77.0F / 255.0F, 1.0F};

  [[nodiscard]] constexpr Color white(float alpha) { return Color{1.0F, 1.0F, 1.0F, alpha}; }

} // namespace desktop_cards
