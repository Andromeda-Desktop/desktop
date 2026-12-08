#pragma once

#include <algorithm>

// Pressing the bar dims only its contents. The glass rim, the input bounds and the panel anchor stay at rest.
constexpr float islandPressContentOpacity(float progress) {
  constexpr float kPressedOpacity = 0.88F;
  return 1.0F + (kPressedOpacity - 1.0F) * std::clamp(progress, 0.0F, 1.0F);
}
