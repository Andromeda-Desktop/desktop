#pragma once

#include <cstdint>
#include <vector>

extern "C" {
#include <wlr/util/box.h>
}

namespace andromeda {

  // A plane of the last frame another DRM master left on a screen.
  struct HeldPlane {
    uint32_t fb = 0;
    uint64_t zpos = 0;
    wlr_box box{};       // on the screen, in pixels of the mode
    wlr_fbox src{};      // in pixels of the framebuffer
    bool opaque = false; // its framebuffer has no alpha
    bool cursor = false;
  };

  // The planes that make up the picture on a screen of this mode, lowest first: without the pointer, what lies outside
  // the screen, and what an opaque plane over the whole screen hides. Empty when no plane covers the screen.
  // One plane is not enough: with a window on a plane of its own, the picture is black or clear where the window shows
  // (enum wlr_scene_plane_layout).
  [[nodiscard]] std::vector<HeldPlane> heldPicture(std::vector<HeldPlane> planes, int modeWidth, int modeHeight);

} // namespace andromeda
