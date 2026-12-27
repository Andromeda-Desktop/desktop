#pragma once

#include <algorithm>
#include <cstdint>

// How mpv resizes a decoded picture to the pixels it is shown at. Each filter costs the GPU a pass or more per frame,
// so a size that needs none gets none.
enum class VideoScaling : std::uint8_t {
  Standard, // mpv's own choice: HDR, whose tone mapping wants every pass
  Direct,   // one bilinear read per pixel, as close to a careful filter on photos and text as mpv's default is
  Shrink,   // an antialiased filter
  Enlarge,  // a sharp filter
};

struct VideoShape {
  std::int64_t width = 0; // decoded pixels
  std::int64_t height = 0;
  std::int64_t shownWidth = 0; // with the pixel aspect applied, before the rotation
  std::int64_t shownHeight = 0;
  std::int64_t rotation = 0; // degrees
  bool hdr = false;

  bool operator==(const VideoShape&) const = default;

  // Width / height as it is seen, 0 while unknown.
  [[nodiscard]] constexpr float aspect() const {
    if (shownWidth <= 0 || shownHeight <= 0) {
      return 0.0F;
    }
    const auto ratio = static_cast<float>(shownWidth) / static_cast<float>(shownHeight);
    return rotation % 180 != 0 ? 1.0F / ratio : ratio;
  }

  // mpv fits the picture into the view and keeps its aspect.
  [[nodiscard]] constexpr VideoScaling scalingFor(int viewWidth, int viewHeight) const {
    if (hdr || rotation % 90 != 0 || width <= 0 || height <= 0 ||
        shownWidth <= 0 || shownHeight <= 0 || viewWidth <= 0 ||
        viewHeight <= 0) {
      return VideoScaling::Standard;
    }
    const bool turned = rotation % 180 != 0;
    const auto across = static_cast<double>(turned ? viewHeight : viewWidth);
    const auto down = static_cast<double>(turned ? viewWidth : viewHeight);
    const double fit = std::min(across / static_cast<double>(shownWidth), down / static_cast<double>(shownHeight));
    const double x = fit * static_cast<double>(shownWidth) / static_cast<double>(width);
    const double y = fit * static_cast<double>(shownHeight) / static_cast<double>(height);
    if (std::max(x, y) > 1.0 + kSame) {
      return VideoScaling::Enlarge;
    }
    // At exactly half size a bilinear read averages the four pixels it stands for; one pixel more or less and the reads
    // drift between averaging and skipping across the picture.
    const auto half = [](double zoom, std::int64_t decoded) {
      return static_cast<std::int64_t>(zoom * static_cast<double>(decoded) + 0.5) * 2 == decoded;
    };
    return std::min(x, y) >= kKeepsDetail || (half(x, width) && half(y, height)) ? VideoScaling::Direct
                                                                                : VideoScaling::Shrink;
  }

private:
  static constexpr double kSame = 0.01;
  static constexpr double kKeepsDetail = 0.66;
};
