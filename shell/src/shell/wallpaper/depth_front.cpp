#include "shell/wallpaper/depth_front.h"

#include "render/programs/wallpaper_sampling_glsl.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace {

  // Bilinear with clamped edges, as the GPU samples the wallpaper.
  float sample(const DepthMask& mask, float u, float v) {
    const float x = std::clamp(u * static_cast<float>(mask.width) - 0.5F, 0.0F, static_cast<float>(mask.width - 1));
    const float y = std::clamp(v * static_cast<float>(mask.height) - 0.5F, 0.0F, static_cast<float>(mask.height - 1));
    const int x0 = static_cast<int>(x);
    const int y0 = static_cast<int>(y);
    const int x1 = std::min(x0 + 1, mask.width - 1);
    const int y1 = std::min(y0 + 1, mask.height - 1);
    const auto at = [&mask](int column, int row) {
      return static_cast<float>(mask.pixels
                                    [static_cast<std::size_t>(row) * static_cast<std::size_t>(mask.width)
                                     + static_cast<std::size_t>(column)]);
    };
    const float fx = x - static_cast<float>(x0);
    const float fy = y - static_cast<float>(y0);
    return std::lerp(std::lerp(at(x0, y0), at(x1, y0), fx), std::lerp(at(x0, y1), at(x1, y1), fx), fy);
  }

} // namespace

std::vector<std::uint8_t> cropDepthFront(const DepthMask& mask, const DepthView& view, const DepthBox& box) {
  if (mask.width <= 0
      || mask.height <= 0
      || mask.sourceWidth <= 0
      || mask.sourceHeight <= 0
      || mask.pixels.size() < static_cast<std::size_t>(mask.width) * static_cast<std::size_t>(mask.height)
      || view.screenWidth <= 0.0F
      || view.screenHeight <= 0.0F
      || box.pixelWidth <= 0
      || box.pixelHeight <= 0) {
    return {};
  }
  const float stepX = static_cast<float>(box.width) / static_cast<float>(box.pixelWidth);
  const float stepY = static_cast<float>(box.height) / static_cast<float>(box.pixelHeight);
  std::vector<std::uint8_t> front(
      static_cast<std::size_t>(box.pixelWidth) * static_cast<std::size_t>(box.pixelHeight), 0
  );
  bool any = false;
  std::size_t at = 0;
  for (int y = 0; y < box.pixelHeight; ++y) {
    const float screenY = static_cast<float>(box.y) + (static_cast<float>(y) + 0.5F) * stepY;
    for (int x = 0; x < box.pixelWidth; ++x, ++at) {
      const float screenX = static_cast<float>(box.x) + (static_cast<float>(x) + 0.5F) * stepX;
      wallpaper_shader::Uv uv = wallpaper_shader::wallpaperUv(
          {screenX / view.screenWidth, screenY / view.screenHeight}, view.screenWidth, view.screenHeight,
          static_cast<float>(mask.sourceWidth), static_cast<float>(mask.sourceHeight), view.fillMode, view.span
      );
      if (view.fillMode == WallpaperFillMode::Repeat) {
        uv = {uv.u - std::floor(uv.u), uv.v - std::floor(uv.v)};
      } else if (uv.u < 0.0F || uv.u > 1.0F || uv.v < 0.0F || uv.v > 1.0F) {
        continue;
      }
      front[at] = static_cast<std::uint8_t>(std::lround(sample(mask, uv.u, uv.v)));
      any = any || front[at] != 0;
    }
  }
  if (!any) {
    return {};
  }
  return front;
}

bool depthFrontReadable(const GlassCoverage& coverage, std::span<const std::uint8_t> front) {
  if (front.size() != coverage.alpha.size()) {
    return false;
  }
  struct Share {
    std::uint64_t covered = 0;
    std::uint64_t hidden = 0;
  };
  const auto share = [&](const GlassGlyph& box) {
    Share out;
    const int right = std::min(box.right, coverage.pixelWidth);
    const int bottom = std::min(box.bottom, coverage.pixelHeight);
    for (int y = std::max(box.top, 0); y < bottom; ++y) {
      for (int x = std::max(box.left, 0); x < right; ++x) {
        const std::size_t at = static_cast<std::size_t>(y) * static_cast<std::size_t>(coverage.pixelWidth)
            + static_cast<std::size_t>(x);
        out.covered += std::uint64_t{coverage.alpha[at]} * 255U;
        out.hidden += std::uint64_t{coverage.alpha[at]} * front[at];
      }
    }
    return out;
  };
  const Share all = share({.left = 0, .top = 0, .right = coverage.pixelWidth, .bottom = coverage.pixelHeight});
  if (all.hidden * 100U > all.covered * 35U) {
    return false;
  }
  return std::ranges::all_of(coverage.glyphs, [&](const GlassGlyph& glyph) {
    const Share one = share(glyph);
    return one.hidden * 2U <= one.covered;
  });
}
