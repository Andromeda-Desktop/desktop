#pragma once

#include "shell/auth/auth_layout.h"

#include <optional>
#include <span>

// Where things of the lock screen editor go: anywhere, over each other too, by the same guides and steps as on the
// desktop (widgets/widget_guides.h). Logical px; scale = ui_scale.
namespace lock_free {

  struct Field {
    float width = 0.0F;
    float height = 0.0F;
    float scale = 1.0F;
    // The other things on the screen.
    std::span<const AuthRect> others;
    // No guides.
    bool loose = false;
  };

  struct Placed {
    AuthRect box;
    // The upright line at this x, and the level one at this y, that the box lies on.
    std::optional<float> x = std::nullopt;
    std::optional<float> y = std::nullopt;
  };

  // `box` with its middle on the screen, where it can always be reached.
  [[nodiscard]] AuthRect kept(AuthRect box, const Field& field);
  // `box` dropped there.
  [[nodiscard]] Placed moved(const AuthRect& box, const Field& field);
  // The same for a box whose top left stays.
  [[nodiscard]] Placed sized(const AuthRect& box, const Field& field);
  // Arrow keys: a step, or a far one, moves it or its bottom right corner.
  [[nodiscard]] AuthRect nudged(AuthRect box, int dx, int dy, bool far, bool resize, const Field& field);

} // namespace lock_free
