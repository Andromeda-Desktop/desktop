#include "wallpaper/depth_front.h"

#include "render/programs/wallpaper_sampling_glsl.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <tuple>
#include <utility>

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
  // Strands: within this share of the radius from the edge, colour alone tells hair, fur and grass from the picture
  // behind them, where the two differ by more than the first of these (0..255) and fully from the second.
  constexpr float kStrandReach = 0.75F;
  constexpr float kStrandFrom = 24.0F;
  constexpr float kStrandFull = 64.0F;
  // What the picture behind differs by from its own mean, in standard deviations, is texture and no strand.
  constexpr float kStrandNoise = 1.8F;
  // A mask at or below this (10 %) is not there, from this (90 %) on it is solid.
  constexpr int kAbsent = 25;
  constexpr int kSolid = 230;
  // Groups of this many pixels or fewer, per box pixel scale squared, are noise of the fit.
  constexpr float kSpeck = 4.0F;
  // An edge's soft rim is this wide, in box pixels per box pixel scale.
  constexpr float kRim = 2.0F;
  // At most this share of what stands in front may be see-through away from such a rim.
  constexpr std::uint64_t kMaxWashPercent = 14;
  // Coverage and front from here on are ink of a part and hide it.
  constexpr std::uint8_t kInk = 128;
  // A scrap of a part that stays in view but is smaller than this share of it is not read as a piece.
  constexpr std::size_t kPiecePercent = 5;
  // How much of one digit and of the whole time may be hidden, in percent, in how many pieces a digit may be seen, and
  // how many digits may be in more than one.
  constexpr std::uint64_t kDigitHidden = 65;
  constexpr std::uint64_t kTimeHidden = 45;
  constexpr int kDigitPieces = 3;
  // Something thin across a digit, a mast or a wire, hides no more than this of it: it reads whole however it is cut.
  constexpr std::uint64_t kThinHidden = 20;
  constexpr int kSplitDigits = 2;
  // A part lower than this share of the tallest is a mark, such as the dots between the hours and the minutes.
  constexpr int kMarkPercent = 40;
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

  struct Extent {
    int left = 0;
    int top = 0;
    int right = 0;
    int bottom = 0;
    [[nodiscard]] std::int64_t area() const { return std::int64_t{right - left} * (bottom - top); }
  };

  // Calls `out(pixels, extent)` for every connected group of pixels for which `is(index)` holds, in the order of each
  // group's first pixel; `diagonal`: pixels that touch at a corner are connected.
  template <typename Is, typename Out>
  void connectedGroups(int width, int height, bool diagonal, const Is& is, const Out& out) {
    const auto across = static_cast<std::size_t>(width);
    const std::size_t size = across * static_cast<std::size_t>(height);
    std::vector<std::uint8_t> seen(size, 0);
    std::vector<std::size_t> pixels;
    for (std::size_t start = 0; start < size; ++start) {
      if (seen[start] != 0 || !is(start)) {
        continue;
      }
      seen[start] = 1;
      pixels.assign(1, start);
      Extent extent{.left = width, .top = height};
      for (std::size_t head = 0; head < pixels.size(); ++head) {
        const int x = static_cast<int>(pixels[head] % across);
        const int y = static_cast<int>(pixels[head] / across);
        extent = {
            std::min(extent.left, x), std::min(extent.top, y), std::max(extent.right, x + 1),
            std::max(extent.bottom, y + 1)
        };
        for (int ny = std::max(y - 1, 0); ny <= std::min(y + 1, height - 1); ++ny) {
          for (int nx = std::max(x - 1, 0); nx <= std::min(x + 1, width - 1); ++nx) {
            const std::size_t next = static_cast<std::size_t>(ny) * across + static_cast<std::size_t>(nx);
            if ((diagonal || nx == x || ny == y) && seen[next] == 0 && is(next)) {
              seen[next] = 1;
              pixels.push_back(next);
            }
          }
        }
      }
      out(std::as_const(pixels), extent);
    }
  }

  // Sets every connected group of at most `largest` pixels for which `is` holds to `to`. A group that reaches the
  // border may go on past it and stays.
  template <typename Is>
  void fillSpecks(
      std::vector<std::uint8_t>& plane, int width, int height, std::size_t largest, const Is& is, std::uint8_t to
  ) {
    std::vector<std::size_t> specks;
    connectedGroups(
        width, height, true, [&](std::size_t at) { return is(plane[at]); },
        [&](const std::vector<std::size_t>& pixels, const Extent& extent) {
          const bool border = extent.left == 0 || extent.top == 0 || extent.right == width || extent.bottom == height;
          if (!border && pixels.size() <= largest) {
            specks.insert(specks.end(), pixels.begin(), pixels.end());
          }
        }
    );
    for (const std::size_t at : specks) {
      plane[at] = to;
    }
  }

  // Whether what stands in front is mostly a wash with no edge to stand behind (flat water or haze the model took for
  // foreground).
  bool washedOut(std::span<const std::uint8_t> front, int width, int height, int rim) {
    const auto valueAt = [&](int x, int y) {
      return int{front[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x)]};
    };
    std::uint64_t some = 0;
    std::uint64_t wash = 0;
    windowSums<std::int32_t, 2>(
        width, height, rim,
        [&](int x, int y) {
          const int value = valueAt(x, y);
          return std::array<std::int32_t, 2>{value <= kAbsent ? 1 : 0, value >= kSolid ? 1 : 0};
        },
        [&](int x, int y, const std::array<std::int32_t, 2>& near, int /*count*/) {
          const int value = valueAt(x, y);
          if (value <= kAbsent) {
            return;
          }
          ++some;
          // An edge's rim has both nothing and solid beside it.
          if (value < kSolid && (near[0] == 0 || near[1] == 0)) {
            ++wash;
          }
        }
    );
    return wash * 100U > some * kMaxWashPercent;
  }

  // Along the edge of `front`, how much of each pixel is the subject: where its colour lies between the mean colours of
  // the solid front and of what is behind it nearby. The fit follows the outline; this follows single strands off it.
  void drawStrands(std::vector<std::uint8_t>& front, std::span<const std::uint8_t> rgb, int width, int height, int radius) {
    const std::vector<std::uint8_t> outline = front;
    const auto index = [width](int x, int y) {
      return static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x);
    };
    // Which pixels have both the front and what is behind it close by.
    const int reach = std::max(1, static_cast<int>(std::lround(static_cast<float>(radius) * kStrandReach)));
    std::vector<std::uint8_t> edge(front.size(), 0);
    windowSums<std::int32_t, 2>(
        width, height, reach,
        [&](int x, int y) {
          const int value = outline[index(x, y)];
          return std::array<std::int32_t, 2>{value <= kAbsent ? 1 : 0, value >= kSolid ? 1 : 0};
        },
        [&](int x, int y, const std::array<std::int32_t, 2>& near, int count) {
          edge[index(x, y)] = near[0] * 20 > count && near[1] * 20 > count ? 1 : 0;
        }
    );
    // Colour sums of the front (0-3), of what is behind (4-7), and the squares of the latter (8).
    windowSums<std::int64_t, 9>(
        width, height, 2 * radius,
        [&](int x, int y) {
          const std::size_t at = index(x, y);
          std::array<std::int64_t, 9> out{};
          // The rim itself is a mix and counts to neither.
          if (edge[at] != 0 && outline[at] > kAbsent && outline[at] < kSolid) {
            return out;
          }
          const std::int64_t r = rgb[at * 3U];
          const std::int64_t g = rgb[at * 3U + 1U];
          const std::int64_t b = rgb[at * 3U + 2U];
          const std::size_t side = outline[at] >= kInk ? 0U : 4U;
          out[side] = r;
          out[side + 1U] = g;
          out[side + 2U] = b;
          out[side + 3U] = 1;
          out[8] = side == 4U ? r * r + g * g + b * b : 0;
          return out;
        },
        [&](int x, int y, const std::array<std::int64_t, 9>& sums, int /*count*/) {
          const std::size_t at = index(x, y);
          if (edge[at] == 0 || sums[3] == 0 || sums[7] == 0) {
            return;
          }
          std::array<float, 3> behind{};
          float apart = 0.0F;
          float along = 0.0F;
          float spread = static_cast<float>(sums[8]) / static_cast<float>(sums[7]);
          for (std::size_t c = 0; c < 3; ++c) {
            behind[c] = static_cast<float>(sums[4 + c]) / static_cast<float>(sums[7]);
            const float step = static_cast<float>(sums[c]) / static_cast<float>(sums[3]) - behind[c];
            apart += step * step;
            along += (static_cast<float>(rgb[at * 3U + c]) - behind[c]) * step;
            spread -= behind[c] * behind[c];
          }
          const float distance = std::sqrt(apart);
          const float trust = std::clamp((distance - kStrandFrom) / (kStrandFull - kStrandFrom), 0.0F, 1.0F);
          if (trust <= 0.0F) {
            return;
          }
          const float noise = std::min(kStrandNoise * std::sqrt(std::max(spread, 0.0F) / 3.0F) / distance, 0.8F);
          const float share = std::clamp((along / apart - noise) / (0.8F - 0.8F * noise), 0.0F, 1.0F);
          const float was = static_cast<float>(outline[at]) / 255.0F;
          // The glass is drawn over the picture, so a half covered pixel still shows what is behind the strand: it
          // counts for a little less than its share, or strands get a rim of the old background.
          const float seen = std::pow(share, 1.25F);
          front[at] = static_cast<std::uint8_t>(std::lround((was + (seen - was) * trust) * 255.0F));
        }
    );
  }

  std::int64_t overlap(const Extent& a, const Extent& b) {
    const int across = std::min(a.right, b.right) - std::max(a.left, b.left);
    const int down = std::min(a.bottom, b.bottom) - std::max(a.top, b.top);
    return across > 0 && down > 0 ? std::int64_t{across} * down : 0;
  }

  // How many pieces of `part` (indices in a plane `width` wide) stay in view in front of `front`.
  int visiblePieces(
      std::span<const std::size_t> part, const Extent& extent, int width, std::span<const std::uint8_t> front
  ) {
    const auto across = static_cast<std::size_t>(width);
    const int wide = extent.right - extent.left;
    const int high = extent.bottom - extent.top;
    std::vector<std::uint8_t> shown(static_cast<std::size_t>(wide) * static_cast<std::size_t>(high), 0);
    for (const std::size_t at : part) {
      if (front[at] < kInk) {
        const std::size_t x = at % across - static_cast<std::size_t>(extent.left);
        const std::size_t y = at / across - static_cast<std::size_t>(extent.top);
        shown[y * static_cast<std::size_t>(wide) + x] = 1;
      }
    }
    int pieces = 0;
    connectedGroups(
        wide, high, false, [&](std::size_t at) { return shown[at] != 0; },
        [&](const std::vector<std::size_t>& piece, const Extent&) {
          pieces += piece.size() * 100U >= part.size() * kPiecePercent ? 1 : 0;
        }
    );
    return pieces;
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
  drawStrands(out, rgb, width, height, radius);
  return out;
}

std::vector<std::uint8_t> cropDepthFront(const DepthMask& mask, const DepthView& view, const DepthBox& box) {
  if (box.width <= 0 || box.pixelWidth <= 0) {
    return {};
  }
  if (mask.exact) {
    DepthSample sample = sampleDepth(mask, view, box, 0);
    for (std::size_t at = 0; at < sample.mask.size(); ++at) {
      sample.mask[at] = sample.inside[at] != 0 ? sample.mask[at] : std::uint8_t{0};
    }
    const bool any = std::ranges::any_of(sample.mask, [](std::uint8_t value) { return value > kAbsent; });
    return any ? std::move(sample.mask) : std::vector<std::uint8_t>{};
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
  std::vector<std::uint8_t> refined = refineDepthFront(sample.mask, sample.rgb, sample.width, sample.height, radius);
  const auto speck = static_cast<std::size_t>(kSpeck * boxScale * boxScale);
  // Light pinholes in what stands in front, then dark dots away from it.
  fillSpecks(refined, sample.width, sample.height, speck, [](std::uint8_t value) { return value < kSolid; }, 255);
  fillSpecks(refined, sample.width, sample.height, speck, [](std::uint8_t value) { return value > kAbsent; }, 0);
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

DepthScreen depthScreen(const DepthMask& mask, const DepthView& view, float scale) {
  // A mask's edge is found in a picture no finer than this, and the map stays under 4 MB.
  constexpr float kMostAcross = 2560.0F;
  // The screen is cut in strips, so that the filter's tables stay small.
  constexpr int kStrip = 240;
  DepthScreen out;
  const float side = std::max(view.screenWidth, view.screenHeight);
  if (side <= 0.0F || scale <= 0.0F) {
    return out;
  }
  out.scale = std::min(scale, kMostAcross / side);
  const int across = static_cast<int>(std::ceil(view.screenWidth));
  const int down = static_cast<int>(std::ceil(view.screenHeight));
  const auto pixels = [&out](int length) { return static_cast<int>(std::lround(static_cast<float>(length) * out.scale)); };
  out.width = pixels(across);
  out.height = pixels(down);
  for (int top = 0; top < down; top += kStrip) {
    const int height = std::min(kStrip, down - top);
    const int first = pixels(top);
    const DepthBox box{
        .x = 0, .y = top, .width = across, .height = height, .pixelWidth = out.width, .pixelHeight = pixels(top + height) - first
    };
    const std::vector<std::uint8_t> strip = cropDepthFront(mask, view, box);
    if (strip.empty()) {
      continue;
    }
    if (out.front.empty()) {
      out.front.assign(static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height), 0);
    }
    std::ranges::copy(strip, out.front.begin() + static_cast<std::ptrdiff_t>(first) * out.width);
  }
  return out;
}

std::vector<std::uint8_t> DepthScreen::crop(const DepthBox& box) const {
  if (front.empty() || box.width <= 0 || box.height <= 0 || box.pixelWidth <= 0 || box.pixelHeight <= 0) {
    return {};
  }
  // Two samples and the weight of the second, in 1/256; outside the screen: none.
  struct Between {
    int first = -1;
    int second = -1;
    std::uint32_t weight = 0;
  };
  const auto between = [this](int from, int length, int count, int size) {
    std::vector<Between> taps;
    taps.reserve(static_cast<std::size_t>(count));
    const float step = static_cast<float>(length) / static_cast<float>(count);
    for (int i = 0; i < count; ++i) {
      const float at = (static_cast<float>(from) + (static_cast<float>(i) + 0.5F) * step) * scale - 0.5F;
      if (at < -0.5F || at > static_cast<float>(size) - 0.5F) {
        taps.push_back({});
        continue;
      }
      const float first = std::floor(at);
      taps.push_back({
          .first = std::max(0, static_cast<int>(first)),
          .second = std::min(size - 1, static_cast<int>(first) + 1),
          .weight = static_cast<std::uint32_t>(std::lround((at - first) * 256.0F)),
      });
    }
    return taps;
  };
  const std::vector<Between> columns = between(box.x, box.width, box.pixelWidth, width);
  const std::vector<Between> rows = between(box.y, box.height, box.pixelHeight, height);
  std::vector<std::uint8_t> out(static_cast<std::size_t>(box.pixelWidth) * static_cast<std::size_t>(box.pixelHeight), 0);
  std::uint8_t any = 0;
  std::size_t at = 0;
  for (const Between& row : rows) {
    if (row.first < 0) {
      at += columns.size();
      continue;
    }
    const std::uint8_t* upper = front.data() + static_cast<std::ptrdiff_t>(row.first) * width;
    const std::uint8_t* lower = front.data() + static_cast<std::ptrdiff_t>(row.second) * width;
    for (const Between& column : columns) {
      if (column.first >= 0) {
        const std::uint32_t top = upper[column.first] * (256U - column.weight) + upper[column.second] * column.weight;
        const std::uint32_t bottom = lower[column.first] * (256U - column.weight) + lower[column.second] * column.weight;
        out[at] = static_cast<std::uint8_t>((top * (256U - row.weight) + bottom * row.weight + 32768U) >> 16U);
        any |= out[at];
      }
      ++at;
    }
  }
  return any != 0 ? out : std::vector<std::uint8_t>{};
}

float DepthScreen::hidden(const DepthBox& box) const {
  constexpr int kPoints = 48;
  if (front.empty() || box.width <= 0 || box.height <= 0) {
    return 0.0F;
  }
  const auto at = [this](int from, int length, int point) {
    const float middle = (static_cast<float>(point) + 0.5F) / static_cast<float>(kPoints);
    return static_cast<int>(std::floor((static_cast<float>(from) + static_cast<float>(length) * middle) * scale));
  };
  std::uint32_t hidden = 0;
  for (int down = 0; down < kPoints; ++down) {
    const int y = at(box.y, box.height, down);
    if (y < 0 || y >= height) {
      continue;
    }
    for (int across = 0; across < kPoints; ++across) {
      const int x = at(box.x, box.width, across);
      if (x >= 0 && x < width) {
        hidden += front[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x)];
      }
    }
  }
  return static_cast<float>(hidden) / (255.0F * static_cast<float>(kPoints * kPoints));
}

float hiddenShare(const GlassCoverage& coverage, std::span<const std::uint8_t> front) {
  if (coverage.alpha.size() != front.size()) {
    return 0.0F;
  }
  std::uint64_t all = 0;
  std::uint64_t hidden = 0;
  for (std::size_t i = 0; i < front.size(); ++i) {
    all += coverage.alpha[i];
    hidden += static_cast<std::uint64_t>(coverage.alpha[i]) * front[i] / 255U;
  }
  return all > 0 ? static_cast<float>(hidden) / static_cast<float>(all) : 0.0F;
}

bool depthFrontReadable(std::span<const GlassCoverage> every, std::span<const std::uint8_t> front) {
  if (every.empty() || std::ranges::any_of(every, [&](const GlassCoverage& face) {
        return face.alpha.size() != front.size();
      })) {
    return false;
  }
  const GlassCoverage& first = every.front();
  const float pixelScale =
      first.width > 0 ? static_cast<float>(first.pixelWidth) / static_cast<float>(first.width) : 1.0F;
  const int rim = std::max(1, static_cast<int>(std::lround(kRim * pixelScale)));
  if (washedOut(front, first.pixelWidth, first.pixelHeight, rim)) {
    return false;
  }

  // What one face shows at a place.
  struct Shown {
    bool any = false;
    int split = 0;           // its digits left in more than one piece
    std::int64_t excess = 0; // ink hidden past kTimeHidden of its ink, in hundredths
  };
  // A digit's place in the time, with the worst any face shows there: a time takes one digit per place.
  struct Place {
    Extent extent;
    int split = 0;
    std::int64_t excess = std::numeric_limits<std::int64_t>::lowest();
  };
  std::vector<Place> places;
  for (const GlassCoverage& face : every) {
    bool readable = true;
    int tallest = 0;
    connectedGroups(
        face.pixelWidth, face.pixelHeight, true, [&](std::size_t at) { return face.alpha[at] >= kInk; },
        [&](const std::vector<std::size_t>&, const Extent& extent) {
          tallest = std::max(tallest, extent.bottom - extent.top);
        }
    );
    std::vector<Shown> shown(places.size());
    connectedGroups(
        face.pixelWidth, face.pixelHeight, true, [&](std::size_t at) { return face.alpha[at] >= kInk; },
        [&](const std::vector<std::size_t>& part, const Extent& extent) {
          if ((extent.bottom - extent.top) * 100 < tallest * kMarkPercent) {
            return;
          }
          std::uint64_t all = 0;
          std::uint64_t behind = 0;
          for (const std::size_t at : part) {
            all += std::uint64_t{face.alpha[at]} * 255U;
            behind += std::uint64_t{face.alpha[at]} * front[at];
          }
          const int pieces = visiblePieces(part, extent, face.pixelWidth, front);
          const bool cut = behind * 100U > all * kThinHidden && pieces > 1;
          readable = readable && behind * 100U <= all * kDigitHidden && (!cut || pieces <= kDigitPieces);
          auto place = std::ranges::find_if(places, [&](const Place& known) {
            return overlap(known.extent, extent) * 2 >= std::min(known.extent.area(), extent.area());
          });
          if (place == places.end()) {
            place = places.insert(places.end(), Place{.extent = extent});
            shown.push_back({});
          }
          Shown& here = shown[static_cast<std::size_t>(place - places.begin())];
          here.any = true;
          here.split += cut ? 1 : 0;
          here.excess += static_cast<std::int64_t>(behind * 100U) - static_cast<std::int64_t>(all * kTimeHidden);
        }
    );
    if (!readable) {
      return false;
    }
    for (std::size_t i = 0; i < places.size(); ++i) {
      if (shown[i].any) {
        places[i].split = std::max(places[i].split, shown[i].split);
        places[i].excess = std::max(places[i].excess, shown[i].excess);
      }
    }
  }
  // A digit or two cut by the scene is depth; more read as damage.
  int split = 0;
  std::int64_t excess = 0;
  for (const Place& place : places) {
    split += place.split;
    excess += place.excess;
  }
  return split <= kSplitDigits && excess <= 0;
}

bool depthReadable(
    const DepthMask& mask, const DepthView& view, const DepthBox& box, std::span<const GlassCoverage> every,
    std::span<const std::uint8_t> front
) {
  if (!depthFrontReadable(every, front)) {
    return false;
  }
  const int way = static_cast<int>(std::lround(mask.sway * view.screenWidth));
  if (way <= 0) {
    return true;
  }
  // The picture moves by it one way as the clock moves the other. A bough goes farther aside than up or down.
  return std::ranges::all_of(
      std::array<std::array<int, 2>, 4>{{{way, 0}, {-way, 0}, {0, way / 2}, {0, -way / 2}}},
      [&](const std::array<int, 2>& by) {
        DepthBox there = box;
        there.x += by[0];
        there.y += by[1];
        const std::vector<std::uint8_t> cut = cropDepthFront(mask, view, there);
        return cut.empty() || depthFrontReadable(every, cut);
      }
  );
}
