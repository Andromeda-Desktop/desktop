#include "capture/screenshot_image.h"

#include "capture/pointer_cursor_capture.h"
#include "compositors/screencopy_util.h"

#include <algorithm>
#include <utility>
#include <wayland-client-protocol.h>

namespace capture {

  ScreenshotImage composeCapturedCursor(ScreencopyImage background, CapturedCursor cursor) {
    const int width = cursor.image.width;
    if (!cursor.visible) {
      return ScreenshotImage{.image = std::move(background), .cursorStatus = CursorToggleStatus::Available};
    }
    const int height = cursor.image.height;
    const int x = cursor.hotspotX;
    const int y = cursor.hotspotY;
    switch (cursor.transform) {
    case WL_OUTPUT_TRANSFORM_90:
      cursor.hotspotX = height - y;
      cursor.hotspotY = x;
      break;
    case WL_OUTPUT_TRANSFORM_180:
      cursor.hotspotX = width - x;
      cursor.hotspotY = height - y;
      break;
    case WL_OUTPUT_TRANSFORM_270:
      cursor.hotspotX = y;
      cursor.hotspotY = width - x;
      break;
    case WL_OUTPUT_TRANSFORM_FLIPPED:
      cursor.hotspotX = width - x;
      break;
    case WL_OUTPUT_TRANSFORM_FLIPPED_90:
      cursor.hotspotX = height - y;
      cursor.hotspotY = width - x;
      break;
    case WL_OUTPUT_TRANSFORM_FLIPPED_180:
      cursor.hotspotY = height - y;
      break;
    case WL_OUTPUT_TRANSFORM_FLIPPED_270:
      cursor.hotspotX = y;
      cursor.hotspotY = x;
      break;
    default:
      break;
    }
    screencopy::transformCapture(cursor.image, static_cast<std::int32_t>(cursor.transform));
    ScreenshotImage result{
        .image = std::move(background),
        .cursorStatus = CursorToggleStatus::Available,
    };
    result.alternative = result.image;
    auto& painted = *result.alternative;
    const std::int64_t left = static_cast<std::int64_t>(cursor.x) - cursor.hotspotX;
    const std::int64_t top = static_cast<std::int64_t>(cursor.y) - cursor.hotspotY;
    const auto x0 = static_cast<int>(std::clamp<std::int64_t>(left, 0, painted.width));
    const auto y0 = static_cast<int>(std::clamp<std::int64_t>(top, 0, painted.height));
    const auto x1 = static_cast<int>(std::clamp<std::int64_t>(left + cursor.image.width, 0, painted.width));
    const auto y1 = static_cast<int>(std::clamp<std::int64_t>(top + cursor.image.height, 0, painted.height));
    for (int destY = y0; destY < y1; ++destY) {
      for (int destX = x0; destX < x1; ++destX) {
        const auto* src = cursor.image.rgba.data()
            + (static_cast<std::size_t>(destY - top) * static_cast<std::size_t>(cursor.image.width)
               + static_cast<std::size_t>(destX - left))
                * 4U;
        if (src[3] == 0) {
          continue;
        }
        auto* dst = painted.rgba.data()
            + (static_cast<std::size_t>(destY) * static_cast<std::size_t>(painted.width)
               + static_cast<std::size_t>(destX))
                * 4U;
        const unsigned alpha = src[3];
        const unsigned remaining = dst[3] * (255U - alpha);
        const unsigned combined = alpha * 255U + remaining;
        for (int channel = 0; channel < 3; ++channel) {
          dst[channel] = static_cast<std::uint8_t>(
              (src[channel] * alpha * 255U + dst[channel] * remaining + combined / 2U) / combined
          );
        }
        dst[3] = static_cast<std::uint8_t>((combined + 127U) / 255U);
      }
    }
    return result;
  }

} // namespace capture
