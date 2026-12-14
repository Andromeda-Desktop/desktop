#pragma once

#include <algorithm>
#include <cstddef>

struct QuickFooterLayout {
  float actionWidth = 0.0F;
  bool wrapActions = false;
  bool showStatus = false;
};

// Four primary actions keep their usual hit targets until an output is narrower
// than one button. Status yields first; after that the actions wrap, never clip.
inline QuickFooterLayout quickFooterLayout(float width, float actionSize, float gap, std::size_t actions,
                                           float minimumStatus, bool hasStatus) {
  const float actionRow = actions == 0 ? 0.0F : actionSize * static_cast<float>(actions)
      + gap * static_cast<float>(actions - 1);
  return {.actionWidth = std::min(width, actionSize),
          .wrapActions = width < actionRow,
          .showStatus = hasStatus && width >= actionRow + gap + minimumStatus};
}
