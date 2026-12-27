#pragma once

#include "render/core/color.h"

#include <array>

class Flex;

namespace settings {

  // Wallpaper stand-in for previews (Displays, Dock): the mockup gradient of the resolved light or dark scheme.
  void applyWallpaperIllustration(Flex& flex);
  // Its three colours, at 0, 0.6 and 1 across.
  [[nodiscard]] std::array<Color, 3> wallpaperIllustrationColors(bool light);

} // namespace settings
