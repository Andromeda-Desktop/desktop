#pragma once

#include <algorithm>
#include <cstdint>

// How mpv resizes a decoded picture to the pixels it is shown at. Each filter costs the GPU a pass or more per frame,
// so a size that needs none gets none.
enum class VideoScaling : std::uint8_t {
  Standard, // mpv's own choice: HDR, whose tone mapping wants every pass
  Direct,   // one bilinear read per pixel: no larger, and no detail falls between the reads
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

  // mpv fits the picture into the view and keeps its aspect.
  [[nodiscard]] constexpr VideoScaling scalingFor(int viewWidth, int viewHeight) const {
    if (hdr || width <= 0 || height <= 0 || shownWidth <= 0 || shownHeight <= 0 || viewWidth <= 0 || viewHeight <= 0) {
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
    // At exactly half size a bilinear read averages the four pixels it stands for.
    const auto half = [](double zoom) { return zoom > 0.5 - kSame / 2.0 && zoom < 0.5 + kSame / 2.0; };
    return std::min(x, y) >= kKeepsDetail || (half(x) && half(y)) ? VideoScaling::Direct : VideoScaling::Shrink;
  }

private:
  static constexpr double kSame = 0.01;
  static constexpr double kKeepsDetail = 0.66;
};
