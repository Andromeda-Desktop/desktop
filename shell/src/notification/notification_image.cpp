#include "notification/notification_image.h"

#include "notification/notification.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <stb/stb_image_resize2.h>
#include <utility>

namespace {
  // Pixels at the largest interface size (1.5) on a screen at 3x: the 32 px tile, and the 292 px picture of a card.
  constexpr double kIconSide = 32.0 * 1.5 * 3.0;
  constexpr double kPictureWidth = 292.0 * 1.5 * 3.0;
} // namespace

bool isNotificationPicture(const NotificationImageData& image) {
  if (image.width <= 0 || image.height <= 0 || std::max(image.width, image.height) < 240) {
    return false;
  }
  const float aspect = static_cast<float>(image.width) / static_cast<float>(image.height);
  return aspect >= 1.2F || aspect <= 0.8F;
}

NotificationImageData fittedNotificationImage(NotificationImageData image) {
  if (image.width <= 0 || image.height <= 0 || image.bitsPerSample != 8 || (image.channels != 3 && image.channels != 4)) {
    return image;
  }
  // Both are drawn to cover their frame: a picture is as wide as it, an icon's shorter side fills it.
  const double scale =
      isNotificationPicture(image) ? kPictureWidth / image.width : kIconSide / std::min(image.width, image.height);
  const std::size_t rowBytes = static_cast<std::size_t>(image.width) * static_cast<std::size_t>(image.channels);
  const std::size_t stride = image.rowStride > 0 ? static_cast<std::size_t>(image.rowStride) : rowBytes;
  if (scale >= 1.0 || stride < rowBytes
      || image.data.size() < static_cast<std::size_t>(image.height - 1) * stride + rowBytes) {
    return image;
  }

  NotificationImageData fitted;
  fitted.width = std::max(1, static_cast<int>(std::lround(image.width * scale)));
  fitted.height = std::max(1, static_cast<int>(std::lround(image.height * scale)));
  fitted.rowStride = fitted.width * image.channels;
  fitted.hasAlpha = image.hasAlpha;
  fitted.channels = image.channels;
  fitted.data.resize(static_cast<std::size_t>(fitted.rowStride) * static_cast<std::size_t>(fitted.height));
  const bool resized = stbir_resize_uint8_srgb(
                           image.data.data(), image.width, image.height, static_cast<int>(stride), fitted.data.data(),
                           fitted.width, fitted.height, fitted.rowStride, image.channels == 4 ? STBIR_RGBA : STBIR_RGB
                       )
      != nullptr;
  return resized ? fitted : image;
}
