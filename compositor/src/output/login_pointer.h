#pragma once

#include <optional>
#include <wayland-server-protocol.h>

extern "C" {
#include <wlr/util/box.h>
}

namespace andromeda {

  // The pointer's plane as the login screen's last frame left it.
  struct LoginPointer {
    wlr_box plane{}; // in pixels of the mode; the corner lies outside when the hot spot is near an edge
    int modeWidth = 0;
    int modeHeight = 0;
  };

  struct LoginPointerPlace {
    double x = 0; // logical, from the output's corner
    double y = 0;
    bool inside = false; // the hot spot lay on this output, not only a part of the picture
  };

  // Where that pointer points on an output of this scale and transform, the hot spot in pixels. Empty for a plane that
  // is no pointer on the screen.
  [[nodiscard]] std::optional<LoginPointerPlace>
  loginPointerPlace(const LoginPointer& pointer, int hotspotX, int hotspotY, double scale, wl_output_transform transform);

} // namespace andromeda
