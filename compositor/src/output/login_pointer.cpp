#include "output/login_pointer.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace andromeda {

  std::optional<LoginPointerPlace>
  loginPointerPlace(const LoginPointer& pointer, int hotspotX, int hotspotY, double scale, wl_output_transform transform) {
    constexpr int kLargestPicture = 1024;
    const wlr_box& plane = pointer.plane;
    const bool pictureFits =
        plane.width > 0 && plane.height > 0 && plane.width <= kLargestPicture && plane.height <= kLargestPicture;
    if (!pictureFits
        || plane.x <= -plane.width
        || plane.y <= -plane.height
        || plane.x >= pointer.modeWidth
        || plane.y >= pointer.modeHeight
        || !std::isfinite(scale)
        || scale <= 0.0) {
      return std::nullopt;
    }
    wlr_box upright{};
    wlr_box_transform(&upright, &plane, transform, pointer.modeWidth, pointer.modeHeight);
    int width = pointer.modeWidth;
    int height = pointer.modeHeight;
    if ((transform & WL_OUTPUT_TRANSFORM_90) != 0) {
      std::swap(width, height);
    }
    const int x = upright.x + hotspotX;
    const int y = upright.y + hotspotY;
    const int onX = std::clamp(x, 0, width - 1);
    const int onY = std::clamp(y, 0, height - 1);
    return LoginPointerPlace{.x = onX / scale, .y = onY / scale, .inside = x == onX && y == onY};
  }

} // namespace andromeda
