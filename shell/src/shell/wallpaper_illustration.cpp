#include "shell/wallpaper_illustration.h"

#include "ui/controls/flex.h"
#include "ui/palette.h"

namespace settings {

  std::array<Color, 3> wallpaperIllustrationColors(bool light) {
    return {rgbHex(light ? 0xF6C9A8 : 0x24161C), rgbHex(light ? 0x9FB6FF : 0x121A33),
            rgbHex(light ? 0x8FE6D2 : 0x0C2A28)};
  }

  void applyWallpaperIllustration(Flex& flex) {
    const auto [a, b, c] = wallpaperIllustrationColors(isResolvedLightTheme());
    flex.setFillGradient(
        GradientDirection::Horizontal, {GradientStop{0.0F, a}, GradientStop{0.6F, b}, GradientStop{0.6F, b}, GradientStop{1.0F, c}}
    );
  }

} // namespace settings
