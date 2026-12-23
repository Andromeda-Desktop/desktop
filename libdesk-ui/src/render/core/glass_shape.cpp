#include "render/core/glass_shape.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numbers>
#include <utility>

namespace {

  // The glow inside the edge ends 11 px in (glass.frag).
  constexpr float kSpread = 12.0F;
  constexpr std::int32_t kNone = -1;
  constexpr std::uint8_t kInside = 128;
  constexpr std::uint32_t kFarOutside = 0x00008080U;

  struct Vec {
    float x = 0.0F;
    float y = 0.0F;
  };

  // The outline as one pixel sees it: the nearest point on it and its outward normal there.
  struct Edge {
    Vec foot;
    Vec normal;
    std::ptrdiff_t pixel = 0;
  };

  // Distance from a pixel's centre to the straight edge that covers `a` of it, positive when the centre is outside.
  float edgeDistance(Vec normal, float a) {
    float gx = std::abs(normal.x);
    float gy = std::abs(normal.y);
    if (gx < gy) {
      std::swap(gx, gy);
    }
    if (gy < 1e-4F) {
      return 0.5F - a;
    }
    const float corner = 0.5F * gy / gx;
    if (a < corner) {
      return 0.5F * (gx + gy) - std::sqrt(2.0F * gx * gy * a);
    }
    if (a < 1.0F - corner) {
      return (0.5F - a) * gx;
    }
    return std::sqrt(2.0F * gx * gy * (1.0F - a)) - 0.5F * (gx + gy);
  }

  std::uint32_t direction(float v) {
    return static_cast<std::uint32_t>(std::lround(128.0F + 127.0F * std::clamp(v, -1.0F, 1.0F)));
  }

} // namespace

GlassShape glassShape(const GlassCoverage& coverage) {
  const int w = coverage.pixelWidth;
  const int h = coverage.pixelHeight;
  if (w <= 2 || h <= 2 || coverage.width <= 0) {
    return {};
  }
  const std::ptrdiff_t row = w;
  const auto count = static_cast<std::size_t>(row * h);
  if (coverage.alpha.size() < count) {
    return {};
  }
  const std::uint8_t* const alpha = coverage.alpha.data();

  // The outermost pixels are taken as clear (kGlassShapeMargin), so every other pixel has eight neighbours.
  std::vector<Edge> edges;
  std::vector<std::int32_t> nearest(count, kNone);
  for (int y = 1; y < h - 1; ++y) {
    for (int x = 1; x < w - 1; ++x) {
      const std::ptrdiff_t at = y * row + x;
      const std::uint8_t* const c = alpha + at;
      const int opposite = 255 - *c;
      if ((*c == 0 || *c == 255) && c[-1] != opposite && c[1] != opposite && c[-row] != opposite
          && c[row] != opposite) {
        continue;
      }
      const auto slope = [](int before, int middle, int after) {
        return static_cast<float>(before + after) + std::numbers::sqrt2_v<float> * static_cast<float>(middle);
      };
      Vec normal{
          slope(c[-row - 1], c[-1], c[row - 1]) - slope(c[-row + 1], c[1], c[row + 1]),
          slope(c[-row - 1], c[-row], c[-row + 1]) - slope(c[row - 1], c[row], c[row + 1]),
      };
      const float length = std::sqrt(normal.x * normal.x + normal.y * normal.y);
      if (length <= 0.0F) {
        continue;
      }
      normal = {normal.x / length, normal.y / length};
      const float d = edgeDistance(normal, static_cast<float>(*c) / 255.0F);
      nearest[static_cast<std::size_t>(at)] = static_cast<std::int32_t>(edges.size());
      edges.push_back({
          .foot = {static_cast<float>(x) - normal.x * d, static_cast<float>(y) - normal.y * d},
          .normal = normal,
          .pixel = at,
      });
    }
  }
  if (edges.empty()) {
    return {};
  }

  const auto squared = [&edges](std::int32_t edge, int x, int y) {
    if (edge == kNone) {
      return std::numeric_limits<float>::max();
    }
    const Vec& foot = edges[static_cast<std::size_t>(edge)].foot;
    const float dx = static_cast<float>(x) - foot.x;
    const float dy = static_cast<float>(y) - foot.y;
    return dx * dx + dy * dy;
  };
  const auto take = [&](int x, int y, const auto& neighbours) {
    std::int32_t* const own = nearest.data() + y * row + x;
    float best = squared(*own, x, y);
    for (const std::ptrdiff_t step : neighbours) {
      if (const std::int32_t other = own[step]; other != *own) {
        if (const float d = squared(other, x, y); d < best) {
          best = d;
          *own = other;
        }
      }
    }
  };
  // Each pixel inside takes the nearest edge its neighbours know, over the rows down and then up.
  const auto sweep = [&](int y, bool forward, const auto& neighbours) {
    for (int i = 1; i < w - 1; ++i) {
      const int x = forward ? i : w - 1 - i;
      if (alpha[y * row + x] >= kInside) {
        take(x, y, neighbours);
      }
    }
  };
  for (int y = 1; y < h - 1; ++y) {
    sweep(y, true, std::array{std::ptrdiff_t{-1}, -row - 1, -row, -row + 1});
    sweep(y, false, std::array{std::ptrdiff_t{1}});
  }
  for (int y = h - 2; y > 0; --y) {
    sweep(y, false, std::array{std::ptrdiff_t{1}, row + 1, row, row - 1});
    sweep(y, true, std::array{std::ptrdiff_t{-1}});
  }

  // Outside, only the pixels next to the outline are drawn: they hold the dark line.
  const std::array ring{-row - 1, -row, -row + 1, std::ptrdiff_t{-1}, std::ptrdiff_t{1}, row - 1, row, row + 1};
  for (std::size_t i = 0; i < edges.size(); ++i) {
    const std::ptrdiff_t from = edges[i].pixel;
    for (const std::ptrdiff_t step : ring) {
      const std::ptrdiff_t at = from + step;
      std::int32_t& known = nearest[static_cast<std::size_t>(at)];
      const auto x = static_cast<int>(at % row);
      const auto y = static_cast<int>(at / row);
      if (alpha[at] < kInside && squared(static_cast<std::int32_t>(i), x, y) < squared(known, x, y)) {
        known = static_cast<std::int32_t>(i);
      }
    }
  }

  const float scale = static_cast<float>(w) / static_cast<float>(coverage.width);
  const float spread = kSpread * scale;
  GlassShape shape{
      .pixels = std::vector<std::uint32_t>(count, kFarOutside),
      .pixelWidth = w,
      .pixelHeight = h,
      .x = coverage.x,
      .y = coverage.y,
      .width = coverage.width,
      .height = coverage.height,
      .spread = kSpread,
  };
  float deepest = 0.0F;
  for (int y = 1; y < h - 1; ++y) {
    for (int x = 1; x < w - 1; ++x) {
      const auto at = static_cast<std::size_t>(y * row + x);
      if (nearest[at] == kNone) {
        continue;
      }
      const Edge& edge = edges[static_cast<std::size_t>(nearest[at])];
      const Vec away{static_cast<float>(x) - edge.foot.x, static_cast<float>(y) - edge.foot.y};
      const float reach = std::sqrt(away.x * away.x + away.y * away.y);
      float d = away.x * edge.normal.x + away.y * edge.normal.y;
      Vec normal = edge.normal;
      // Next to the outline the edge is a straight line; further off only its nearest point counts.
      if (reach > 1.5F) {
        const float side = alpha[at] >= kInside ? -1.0F : 1.0F;
        d = side * reach;
        normal = {side * away.x / reach, side * away.y / reach};
      }
      deepest = std::max(deepest, -d);
      const float level = std::clamp(0.5F - d / (2.0F * spread), 0.0F, 1.0F);
      const auto value = static_cast<std::uint32_t>(std::lround(level * 65535.0F));
      shape.pixels[at] =
          ((value >> 8U) << 24U) | ((value & 0xFFU) << 16U) | (direction(normal.x) << 8U) | direction(normal.y);
    }
  }
  shape.thickness = 2.0F * deepest / scale;
  return shape;
}
