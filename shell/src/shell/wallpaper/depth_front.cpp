#include "shell/wallpaper/depth_front.h"

#include "render/programs/wallpaper_sampling_glsl.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <tuple>

namespace {

  // The long side of the depth model's input: its mask is blurred and off by a few of these pixels, however large the
  // picture is.
  constexpr float kModelSide = 518.0F;
  constexpr float kRadiusInModelPixels = 3.0F;
  constexpr int kMinRadius = 2;
  // The window sums of the filter stay within 32 bits up to here.
  constexpr int kMaxRadius = 64;
  // How closely the filter follows the picture's edges; in 0..1 colour, squared.
  constexpr float kSmoothness = 1e-4F;
  // The filtered mask goes from nothing to full over this much, around one half.
  constexpr float kRamp = 0.3F;
  // A coarse mask at or below this (10 %) is not there.
  constexpr int kAbsent = 25;
  // A radius of this many pixels or more per step finds the fit on a coarser grid.
  constexpr int kRadiusPerStep = 7;
  constexpr std::uint32_t kWeightOne = 2048;

  // Where one column or row of a box falls in the mask: two texels and the weight of the second. Bilinear with clamped
  // edges, as the GPU samples the wallpaper.
  struct Tap {
    std::size_t first = 0;
    std::size_t second = 0;
    std::uint32_t weight = 0;
    bool inside = true;
  };

  Tap tap(float t, int size, bool repeat) {
    Tap out;
    if (repeat) {
      t -= std::floor(t);
    } else {
      out.inside = t >= 0.0F && t <= 1.0F;
    }
    const float at = std::clamp(t * static_cast<float>(size) - 0.5F, 0.0F, static_cast<float>(size - 1));
    out.first = static_cast<std::size_t>(at);
    out.second = std::min(out.first + 1, static_cast<std::size_t>(size - 1));
    out.weight = static_cast<std::uint32_t>(
        std::lround((at - static_cast<float>(out.first)) * static_cast<float>(kWeightOne))
    );
    return out;
  }

  // The sums of K values over the (2r+1)² window around each pixel, cut at the borders; holds one row of column sums.
  template <typename T, std::size_t K, typename Value, typename Out>
  void windowSums(int width, int height, int radius, const Value& value, const Out& out) {
    using Sums = std::array<T, K>;
    std::vector<Sums> columns(static_cast<std::size_t>(width), Sums{});
    const auto add = [](Sums& to, const Sums& from, T sign) {
      for (std::size_t k = 0; k < K; ++k) {
        to[k] += sign * from[k];
      }
    };
    const auto addRow = [&](int y, T sign) {
      for (int x = 0; x < width; ++x) {
        add(columns[static_cast<std::size_t>(x)], value(x, y), sign);
      }
    };
    for (int y = 0; y < std::min(radius, height); ++y) {
      addRow(y, T{1});
    }
    for (int y = 0; y < height; ++y) {
      if (y + radius < height) {
        addRow(y + radius, T{1});
      }
      if (y - radius - 1 >= 0) {
        addRow(y - radius - 1, T{-1});
      }
      const int rows = std::min(y + radius, height - 1) - std::max(y - radius, 0) + 1;
      Sums window{};
      for (int x = 0; x < std::min(radius, width); ++x) {
        add(window, columns[static_cast<std::size_t>(x)], T{1});
      }
      for (int x = 0; x < width; ++x) {
        if (x + radius < width) {
          add(window, columns[static_cast<std::size_t>(x + radius)], T{1});
        }
        if (x - radius - 1 >= 0) {
          add(window, columns[static_cast<std::size_t>(x - radius - 1)], T{-1});
        }
        const int count = rows * (std::min(x + radius, width - 1) - std::max(x - radius, 0) + 1);
        out(x, y, window, count);
      }
    }
  }

} // namespace

DepthSample sampleDepth(const DepthMask& mask, const DepthView& view, const DepthBox& box, int margin) {
  DepthSample out;
  if (mask.width <= 0
      || mask.height <= 0
      || mask.sourceWidth <= 0
      || mask.sourceHeight <= 0
      || mask.pixels.size() < static_cast<std::size_t>(mask.width) * static_cast<std::size_t>(mask.height) * 4U
      || view.screenWidth <= 0.0F
      || view.screenHeight <= 0.0F
      || box.pixelWidth <= 0
      || box.pixelHeight <= 0
      || margin < 0) {
    return out;
  }
  out.width = box.pixelWidth + 2 * margin;
  out.height = box.pixelHeight + 2 * margin;
  const std::size_t size = static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height);
  out.mask.resize(size);
  out.rgb.resize(size * 3U);
  out.inside.resize(size);
  const float stepX = static_cast<float>(box.width) / static_cast<float>(box.pixelWidth);
  const float stepY = static_cast<float>(box.height) / static_cast<float>(box.pixelHeight);
  const bool repeat = view.fillMode == WallpaperFillMode::Repeat;
  const auto uvAt = [&](int x, int y) {
    const float screenX = static_cast<float>(box.x) + (static_cast<float>(x - margin) + 0.5F) * stepX;
    const float screenY = static_cast<float>(box.y) + (static_cast<float>(y - margin) + 0.5F) * stepY;
    return wallpaper_shader::wallpaperUv(
        {screenX / view.screenWidth, screenY / view.screenHeight}, view.screenWidth, view.screenHeight,
        static_cast<float>(mask.sourceWidth), static_cast<float>(mask.sourceHeight), view.fillMode, view.span
    );
  };
  // Every fill mode maps each axis on its own, so a column's and a row's place are found once.
  std::vector<Tap> columns;
  columns.reserve(static_cast<std::size_t>(out.width));
  for (int x = 0; x < out.width; ++x) {
    columns.push_back(tap(uvAt(x, 0).u, mask.width, repeat));
  }
  std::size_t at = 0;
  for (int y = 0; y < out.height; ++y) {
    const Tap row = tap(uvAt(0, y).v, mask.height, repeat);
    const std::uint8_t* upper = mask.pixels.data() + row.first * static_cast<std::size_t>(mask.width) * 4U;
    const std::uint8_t* lower = mask.pixels.data() + row.second * static_cast<std::size_t>(mask.width) * 4U;
    for (const Tap& column : columns) {
      const std::uint32_t right = column.weight;
      const std::uint32_t left = kWeightOne - right;
      std::array<std::uint8_t, 4> pixel{};
      for (std::size_t c = 0; c < 4; ++c) {
        const std::uint32_t top = upper[column.first * 4U + c] * left + upper[column.second * 4U + c] * right;
        const std::uint32_t bottom = lower[column.first * 4U + c] * left + lower[column.second * 4U + c] * right;
        pixel[c] = static_cast<std::uint8_t>(
            (top * (kWeightOne - row.weight) + bottom * row.weight + kWeightOne * kWeightOne / 2)
            / (kWeightOne * kWeightOne)
        );
      }
      out.rgb[at * 3U] = pixel[0];
      out.rgb[at * 3U + 1U] = pixel[1];
      out.rgb[at * 3U + 2U] = pixel[2];
      out.mask[at] = pixel[3];
      out.inside[at] = column.inside && row.inside ? 1 : 0;
      ++at;
    }
  }
  return out;
}

std::vector<std::uint8_t> refineDepthFront(
    std::span<const std::uint8_t> mask, std::span<const std::uint8_t> rgb, int width, int height, int radius
) {
  const std::size_t size = static_cast<std::size_t>(std::max(width, 0)) * static_cast<std::size_t>(std::max(height, 0));
  if (size == 0 || mask.size() != size || rgb.size() != size * 3U) {
    return {};
  }
  radius = std::clamp(radius, 1, kMaxRadius);
  const auto index = [](int x, int y, int across) {
    return static_cast<std::size_t>(y) * static_cast<std::size_t>(across) + static_cast<std::size_t>(x);
  };
  // The fit changes slowly, so a large radius finds it on the means of step x step blocks and applies it at full size
  // (He and Sun, fast guided filter).
  const int step = std::max(1, radius / kRadiusPerStep);
  const int lowWidth = (width + step - 1) / step;
  const int lowHeight = (height + step - 1) / step;
  const int lowRadius = std::max(1, (radius + step / 2) / step);
  std::vector<std::array<std::uint8_t, 4>> low(
      static_cast<std::size_t>(lowWidth) * static_cast<std::size_t>(lowHeight)
  );
  for (int by = 0; by < lowHeight; ++by) {
    for (int bx = 0; bx < lowWidth; ++bx) {
      std::array<std::uint32_t, 4> sum{};
      std::uint32_t count = 0;
      for (int y = by * step; y < std::min((by + 1) * step, height); ++y) {
        for (int x = bx * step; x < std::min((bx + 1) * step, width); ++x, ++count) {
          const std::size_t at = index(x, y, width);
          sum[0] += rgb[at * 3U];
          sum[1] += rgb[at * 3U + 1U];
          sum[2] += rgb[at * 3U + 2U];
          sum[3] += mask[at];
        }
      }
      for (std::size_t c = 0; c < 4; ++c) {
        low[index(bx, by, lowWidth)][c] = static_cast<std::uint8_t>((sum[c] + count / 2) / count);
      }
    }
  }
  // In every window the mask is taken as a·colour + b (the best fit there); a pixel's value is the mean of the fits of
  // the windows that hold it.
  std::vector<std::array<float, 4>> fit(low.size());
  constexpr float kEpsilon = kSmoothness * 255.0F * 255.0F;
  windowSums<std::int32_t, 13>(
      lowWidth, lowHeight, lowRadius,
      [&](int x, int y) {
        const auto& pixel = low[index(x, y, lowWidth)];
        const std::int32_t r = pixel[0];
        const std::int32_t g = pixel[1];
        const std::int32_t b = pixel[2];
        const std::int32_t p = pixel[3];
        return std::array<std::int32_t, 13>{r,     g,     b,     r * r, r * g, r * b, g * g,
                                            g * b, b * b, p,     r * p, g * p, b * p};
      },
      [&](int x, int y, const std::array<std::int32_t, 13>& sums, int count) {
        const float n = static_cast<float>(count);
        const auto mean = [&](std::size_t k) { return static_cast<float>(sums[k]) / n; };
        const float r = mean(0);
        const float g = mean(1);
        const float b = mean(2);
        const float p = mean(9);
        const float vrr = mean(3) - r * r + kEpsilon;
        const float vrg = mean(4) - r * g;
        const float vrb = mean(5) - r * b;
        const float vgg = mean(6) - g * g + kEpsilon;
        const float vgb = mean(7) - g * b;
        const float vbb = mean(8) - b * b + kEpsilon;
        const float crp = mean(10) - r * p;
        const float cgp = mean(11) - g * p;
        const float cbp = mean(12) - b * p;
        const float i00 = vgg * vbb - vgb * vgb;
        const float i01 = vrb * vgb - vrg * vbb;
        const float i02 = vrg * vgb - vrb * vgg;
        const float i11 = vrr * vbb - vrb * vrb;
        const float i12 = vrb * vrg - vrr * vgb;
        const float i22 = vrr * vgg - vrg * vrg;
        const float det = vrr * i00 + vrg * i01 + vrb * i02;
        const float ar = (i00 * crp + i01 * cgp + i02 * cbp) / det;
        const float ag = (i01 * crp + i11 * cgp + i12 * cbp) / det;
        const float ab = (i02 * crp + i12 * cgp + i22 * cbp) / det;
        fit[index(x, y, lowWidth)] = {ar, ag, ab, p - ar * r - ag * g - ab * b};
      }
  );
  std::vector<std::array<float, 4>> mean(low.size());
  windowSums<double, 4>(
      lowWidth, lowHeight, lowRadius,
      [&](int x, int y) {
        const auto& f = fit[index(x, y, lowWidth)];
        return std::array<double, 4>{f[0], f[1], f[2], f[3]};
      },
      [&](int x, int y, const std::array<double, 4>& sums, int count) {
        for (std::size_t k = 0; k < 4; ++k) {
          mean[index(x, y, lowWidth)][k] = static_cast<float>(sums[k] / count);
        }
      }
  );
  // Pixels with some of the coarse mask within the radius.
  std::vector<std::uint8_t> near(size);
  windowSums<std::int32_t, 1>(
      width, height, radius,
      [&](int x, int y) { return std::array<std::int32_t, 1>{mask[index(x, y, width)] > kAbsent ? 1 : 0}; },
      [&](int x, int y, const std::array<std::int32_t, 1>& masked, int /*count*/) {
        near[index(x, y, width)] = masked[0] > 0 ? 1 : 0;
      }
  );
  // Where a pixel centre lies between the block centres.
  const auto between = [step](int at, int blocks) {
    const float pos = std::clamp(
        (static_cast<float>(at) + 0.5F) / static_cast<float>(step) - 0.5F, 0.0F, static_cast<float>(blocks - 1)
    );
    const int first = static_cast<int>(pos);
    return std::tuple{first, std::min(first + 1, blocks - 1), pos - static_cast<float>(first)};
  };
  std::vector<std::tuple<int, int, float>> columns;
  columns.reserve(static_cast<std::size_t>(width));
  for (int x = 0; x < width; ++x) {
    columns.push_back(between(x, lowWidth));
  }
  // The mean fit along one pixel row.
  std::vector<std::array<float, 4>> row(static_cast<std::size_t>(lowWidth));
  std::vector<std::uint8_t> out(size, 0);
  std::size_t at = 0;
  for (int y = 0; y < height; ++y) {
    const auto [top, bottom, fy] = between(y, lowHeight);
    for (int x = 0; x < lowWidth; ++x) {
      for (std::size_t k = 0; k < 4; ++k) {
        const float upper = mean[index(x, top, lowWidth)][k];
        row[static_cast<std::size_t>(x)][k] = upper + (mean[index(x, bottom, lowWidth)][k] - upper) * fy;
      }
    }
    for (const auto& [left, right, fx] : columns) {
      if (near[at] != 0) {
        const auto& a = row[static_cast<std::size_t>(left)];
        const auto& b = row[static_cast<std::size_t>(right)];
        const auto value = [&](std::size_t k) { return a[k] + (b[k] - a[k]) * fx; };
        const float q =
            (value(0) * rgb[at * 3U] + value(1) * rgb[at * 3U + 1U] + value(2) * rgb[at * 3U + 2U] + value(3)) / 255.0F;
        out[at] = static_cast<std::uint8_t>(std::clamp((q - 0.5F) / kRamp + 0.5F, 0.0F, 1.0F) * 255.0F + 0.5F);
      }
      ++at;
    }
  }
  return out;
}

std::vector<std::uint8_t> cropDepthFront(const DepthMask& mask, const DepthView& view, const DepthBox& box) {
  if (box.width <= 0 || box.pixelWidth <= 0) {
    return {};
  }
  const float boxScale = static_cast<float>(box.pixelWidth) / static_cast<float>(box.width);
  const int radius = std::clamp(
      static_cast<int>(std::lround(
          std::max(view.screenWidth, view.screenHeight) * boxScale * kRadiusInModelPixels / kModelSide
      )),
      kMinRadius, kMaxRadius
  );
  // A pixel's value draws on fits up to `radius` away, each on pixels up to `radius` from it.
  const int margin = 2 * radius;
  const DepthSample sample = sampleDepth(mask, view, box, margin);
  if (std::ranges::none_of(sample.mask, [](std::uint8_t value) { return value > kAbsent; })) {
    return {};
  }
  const std::vector<std::uint8_t> refined =
      refineDepthFront(sample.mask, sample.rgb, sample.width, sample.height, radius);
  std::vector<std::uint8_t> front(
      static_cast<std::size_t>(box.pixelWidth) * static_cast<std::size_t>(box.pixelHeight), 0
  );
  bool any = false;
  std::size_t at = 0;
  for (int y = 0; y < box.pixelHeight; ++y) {
    std::size_t from = static_cast<std::size_t>(y + margin) * static_cast<std::size_t>(sample.width)
        + static_cast<std::size_t>(margin);
    for (int x = 0; x < box.pixelWidth; ++x, ++at, ++from) {
      front[at] = sample.inside[from] != 0 ? refined[from] : 0;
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
