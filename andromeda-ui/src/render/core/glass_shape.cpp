#include "render/core/glass_shape.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <functional>
#include <limits>
#include <numbers>
#include <utility>

namespace {

  // The glow inside the edge ends 11 px in (glass.frag).
  constexpr float kSpread = 12.0F;
  // The compositor takes that much along the map's edges as clear (scene_output_choose_blur_sources).
  static_assert(kSpread <= kGlassShapeMargin);
  // The shadow of what stands in front: its blur, how far it falls, and its strength; lengths are surface px.
  constexpr float kShadowRadius = 7.0F;
  constexpr float kShadowRight = 2.0F;
  constexpr float kShadowDown = 4.0F;
  constexpr float kShadow = 0.80F;
  constexpr unsigned kShareBits = 22; // exact, in 32 bits, for a window of up to a hundred pixels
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

  // The pixels of `alpha` with its shadow: two box blurs, close enough to a round one, moved down and a little right,
  // as the light comes from above, as on the rim. `pixelsOf` gives the place of a row.
  void frontPart(
      std::span<const std::uint8_t> alpha, int width, int height, int radius, int dx, int dy,
      const std::function<std::uint32_t*(int)>& pixelsOf
  ) {
    const auto across = static_cast<std::size_t>(width);
    const auto down = static_cast<std::size_t>(height);
    std::vector<std::uint8_t> shade(alpha.begin(), alpha.end());
    std::vector<std::uint8_t> blurred(shade.size());
    const int window = 2 * radius + 1;
    // Divides by the window, exactly for all that the bytes in it add up to; past an end the last pixel goes on.
    const std::uint32_t share = (1U << kShareBits) / static_cast<std::uint32_t>(window) + 1;
    const auto mean = [share, half = static_cast<std::uint32_t>(window / 2)](std::uint32_t sum) {
      return static_cast<std::uint8_t>((sum + half) * share >> kShareBits);
    };
    std::vector<std::uint8_t> line(across + static_cast<std::size_t>(window));
    const auto rows = [&](const std::vector<std::uint8_t>& from, std::vector<std::uint8_t>& to) {
      for (std::size_t y = 0; y < down; ++y) {
        const std::uint8_t* row = from.data() + y * across;
        std::uint8_t* out = to.data() + y * across;
        // The row with its ends going on: line[x + radius] is the pixel x.
        std::ranges::fill_n(line.begin(), radius, row[0]);
        std::ranges::copy(row, row + across, line.begin() + radius);
        std::ranges::fill_n(line.begin() + radius + width, radius + 1, row[across - 1]);
        std::uint32_t sum = 0;
        for (int x = 0; x < window; ++x) {
          sum += line[static_cast<std::size_t>(x)];
        }
        const std::uint8_t* leaves = line.data();
        const std::uint8_t* enters = leaves + window;
        for (int x = 0; x < width; ++x) {
          out[x] = mean(sum);
          sum += enters[x];
          sum -= leaves[x];
        }
      }
    };
    std::vector<std::uint32_t> sums(across);
    const auto columns = [&](const std::vector<std::uint8_t>& from, std::vector<std::uint8_t>& to) {
      const auto row = [&](int y) {
        return from.data() + static_cast<std::size_t>(std::clamp(y, 0, height - 1)) * across;
      };
      std::ranges::fill(sums, 0U);
      for (int y = -radius; y <= radius; ++y) {
        for (std::size_t x = 0; x < across; ++x) {
          sums[x] += row(y)[x];
        }
      }
      for (int y = 0; y < height; ++y) {
        std::uint8_t* out = to.data() + static_cast<std::size_t>(y) * across;
        const std::uint8_t* enters = row(y + radius + 1);
        const std::uint8_t* leaves = row(y - radius);
        for (std::size_t x = 0; x < across; ++x) {
          out[x] = mean(sums[x]);
          sums[x] += enters[x];
          sums[x] -= leaves[x];
        }
      }
    };
    for (int pass = 0; pass < 2; ++pass) {
      rows(shade, blurred);
      columns(blurred, shade);
    }
    for (int y = 0; y < height; ++y) {
      const std::size_t from = static_cast<std::size_t>(std::clamp(y - dy, 0, height - 1)) * across;
      std::uint32_t* out = pixelsOf(y);
      const std::uint8_t* row = alpha.data() + static_cast<std::size_t>(y) * across;
      for (int x = 0; x < width; ++x) {
        const float dark = kShadow * static_cast<float>(shade[from + static_cast<std::size_t>(std::clamp(x - dx, 0, width - 1))]);
        out[x] = std::uint32_t{row[x]} << 24U | static_cast<std::uint32_t>(dark + 0.5F) << 16U;
      }
    }
  }

} // namespace

GlassCoverage coarser(const GlassCoverage& coverage, int most) {
  const int w = coverage.pixelWidth;
  const int h = coverage.pixelHeight;
  int step = 1;
  while ((w + step - 1) / step * ((h + step - 1) / step) > std::max(most, 1)) {
    ++step;
  }
  if (step == 1) {
    return coverage;
  }
  GlassCoverage out = coverage;
  out.pixelWidth = (w + step - 1) / step;
  out.pixelHeight = (h + step - 1) / step;
  const auto across = static_cast<std::size_t>(out.pixelWidth);
  out.alpha.assign(across * static_cast<std::size_t>(out.pixelHeight), 0);
  std::vector<std::uint32_t> sums(across);
  for (int y = 0; y < out.pixelHeight; ++y) {
    std::ranges::fill(sums, 0U);
    for (int from = y * step; from < std::min((y + 1) * step, h); ++from) {
      const std::uint8_t* const row = coverage.alpha.data() + static_cast<std::ptrdiff_t>(from) * w;
      const int whole = w / step;
      for (int i = 0; i < whole; ++i) {
        std::uint32_t sum = 0;
        for (const std::uint8_t* px = row + static_cast<std::ptrdiff_t>(i) * step; px < row + (static_cast<std::ptrdiff_t>(i) + 1) * step; ++px) {
          sum += *px;
        }
        sums[static_cast<std::size_t>(i)] += sum;
      }
      for (int x = whole * step; x < w; ++x) {
        sums[static_cast<std::size_t>(whole)] += row[x];
      }
    }
    for (std::size_t x = 0; x < across; ++x) {
      out.alpha[static_cast<std::size_t>(y) * across + x] =
          static_cast<std::uint8_t>(sums[x] / static_cast<std::uint32_t>(step * step));
    }
  }
  return out;
}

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
  // Each pixel takes the nearest edge its neighbours know, over the rows down and then up: inside for the glass's bent
  // edge, outside for the shadow it casts.
  const auto sweep = [&](int y, bool forward, const auto& neighbours) {
    for (int i = 1; i < w - 1; ++i) {
      take(forward ? i : w - 1 - i, y, neighbours);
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
      if (d >= spread) {
        continue;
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

std::vector<std::uint32_t> glassFront(std::span<const std::uint8_t> alpha, int width, int height, float scale) {
  const auto across = static_cast<std::size_t>(std::max(width, 0));
  const auto down = static_cast<std::size_t>(std::max(height, 0));
  if (alpha.empty() || alpha.size() != across * down) {
    return {};
  }
  const int radius = std::max(1, static_cast<int>(std::lround(kShadowRadius * scale)));
  const int dx = static_cast<int>(std::lround(kShadowRight * scale));
  const int dy = static_cast<int>(std::lround(kShadowDown * scale));
  // What stands in front is often a small part: only there and as far as its shadow reaches is there work.
  int left = width;
  int top = height;
  int right = 0;
  int bottom = 0;
  for (int y = 0; y < height; ++y) {
    const auto row = alpha.subspan(static_cast<std::size_t>(y) * across, across);
    const auto first = std::ranges::find_if(row, [](std::uint8_t a) { return a != 0; });
    if (first == row.end()) {
      continue;
    }
    const auto last = std::ranges::find_if(row.rbegin(), row.rend(), [](std::uint8_t a) { return a != 0; });
    left = std::min(left, static_cast<int>(first - row.begin()));
    right = std::max(right, width - static_cast<int>(last - row.rbegin()));
    top = std::min(top, y);
    bottom = y + 1;
  }
  std::vector<std::uint32_t> pixels(alpha.size());
  if (bottom == 0) {
    return pixels;
  }
  const int reach = 2 * radius + 1;
  left = std::max(left - reach, 0);
  top = std::max(top - reach, 0);
  right = std::min(right + reach + dx, width);
  bottom = std::min(bottom + reach + dy, height);
  const int partWidth = right - left;
  const int partHeight = bottom - top;
  const auto partAcross = static_cast<std::size_t>(partWidth);
  std::vector<std::uint8_t> part(partAcross * static_cast<std::size_t>(partHeight));
  for (int y = 0; y < partHeight; ++y) {
    std::ranges::copy(
        alpha.subspan(static_cast<std::size_t>(top + y) * across + static_cast<std::size_t>(left), partAcross),
        part.begin() + static_cast<std::ptrdiff_t>(y) * partWidth
    );
  }
  frontPart(part, partWidth, partHeight, radius, dx, dy, [&](int y) {
    return pixels.data() + static_cast<std::size_t>(top + y) * across + static_cast<std::size_t>(left);
  });
  return pixels;
}
