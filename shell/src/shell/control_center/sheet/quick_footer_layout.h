#pragma once

#include <algorithm>
#include <cstddef>

struct QuickFooterLayout {
  float actionWidth = 0.0F;
  bool wrapActions = false;
};

// Four primary actions keep their usual hit targets until an output is narrower
// than one button. Actions wrap instead of clipping.
inline QuickFooterLayout quickFooterLayout(float width, float actionSize, float gap, std::size_t actions) {
  const float actionRow = actions == 0 ? 0.0F : actionSize * static_cast<float>(actions)
      + gap * static_cast<float>(actions - 1);
  return {.actionWidth = std::min(width, actionSize),
          .wrapActions = width < actionRow};
}
