#include "markup/annotation_redact.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace markup {
  namespace {

    constexpr int kSteps = 16;
    // Enough to know a cell's color; more only costs time.
    constexpr int kSamplesPerSide = 64;
    // Soft shapes are drawn with this many pixels a grain and enlarged.
    constexpr double kPixelsPerGrain = 4.0;
    // How far the shapes go, of how far the pixels went.
    constexpr double kLoudness = 0.6;

    using Channels = std::array<double, 4>; // b, g, r, a, 0 to 255

    [[nodiscard]] Channels channelsOf(std::uint32_t pixel) {
      return {
          static_cast<double>(pixel & 0xFFU),
          static_cast<double>((pixel >> 8U) & 0xFFU),
          static_cast<double>((pixel >> 16U) & 0xFFU),
          static_cast<double>(pixel >> 24U),
      };
    }

    [[nodiscard]] double coarse(double value) {
      constexpr double kStep = 255.0 / (kSteps - 1);
      return std::round(value / kStep) * kStep;
    }

    // -1 to 1, the same for the same place and seed.
    [[nodiscard]] double noise(int x, int y, std::uint32_t seed) {
      std::uint32_t h =
          seed ^ (static_cast<std::uint32_t>(x) * 0x9E3779B1U) ^ (static_cast<std::uint32_t>(y) * 0x85EBCA77U);
      h = (h ^ (h >> 15U)) * 0x2C1B3C6DU;
      h = (h ^ (h >> 12U)) * 0x297A2D39U;
      h ^= h >> 15U;
      return (static_cast<double>(h) / 2147483647.5) - 1.0;
    }

    [[nodiscard]] double softNoise(double x, double y, std::uint32_t seed) {
      const double left = std::floor(x);
      const double top = std::floor(y);
      const auto ease = [](double t) { return t * t * (3.0 - (2.0 * t)); };
      const double u = ease(x - left);
      const double v = ease(y - top);
      const int ix = static_cast<int>(left);
      const int iy = static_cast<int>(top);
      const double upper = std::lerp(noise(ix, iy, seed), noise(ix + 1, iy, seed), u);
      const double lower = std::lerp(noise(ix, iy + 1, seed), noise(ix + 1, iy + 1, seed), u);
      return std::lerp(upper, lower, v);
    }

  } // namespace

  Redaction redact(const ArgbView& picture, PixelRect part, double grain, double cell, std::uint32_t seed) {
    const int left = std::max(part.x, 0);
    const int top = std::max(part.y, 0);
    const int right = std::min(part.x + part.width, picture.width);
    const int bottom = std::min(part.y + part.height, picture.height);
    if (picture.pixels == nullptr || right <= left || bottom <= top) {
      return {};
    }
    grain = std::max(grain, 2.0);
    cell = std::max(cell, grain);

    // Cells: their rough colors, and how far the pixels lie from them.
    const int columns = std::max(1, static_cast<int>(part.width / cell));
    const int rows = std::max(1, static_cast<int>(part.height / cell));
    std::vector<Channels> colors(static_cast<std::size_t>(columns) * static_cast<std::size_t>(rows));
    double spread = 0.0;
    std::size_t counted = 0;
    for (int row = 0; row < rows; ++row) {
      for (int column = 0; column < columns; ++column) {
        const auto edge = [](int start, int length, int i, int of, int low, int high) {
          return std::clamp(start + static_cast<int>(static_cast<std::int64_t>(length) * i / of), low, high);
        };
        int x0 = edge(part.x, part.width, column, columns, left, right);
        int x1 = edge(part.x, part.width, column + 1, columns, left, right);
        int y0 = edge(part.y, part.height, row, rows, top, bottom);
        int y1 = edge(part.y, part.height, row + 1, rows, top, bottom);
        // A cell outside the picture takes the nearest edge.
        x0 = std::min(x0, right - 1);
        y0 = std::min(y0, bottom - 1);
        x1 = std::max(x1, x0 + 1);
        y1 = std::max(y1, y0 + 1);
        const int skipX = std::max(1, (x1 - x0) / kSamplesPerSide);
        const int skipY = std::max(1, (y1 - y0) / kSamplesPerSide);

        Channels sum{};
        double squares = 0.0;
        std::size_t samples = 0;
        for (int y = y0; y < y1; y += skipY) {
          const std::uint32_t* line = picture.pixels + (static_cast<std::ptrdiff_t>(y) * picture.stride);
          for (int x = x0; x < x1; x += skipX) {
            const Channels c = channelsOf(line[x]);
            for (std::size_t i = 0; i < 4; ++i) {
              sum[i] += c[i];
            }
            squares += (c[0] * c[0]) + (c[1] * c[1]) + (c[2] * c[2]);
            ++samples;
          }
        }
        Channels& color = colors
            [(static_cast<std::size_t>(row) * static_cast<std::size_t>(columns)) + static_cast<std::size_t>(column)];
        const auto n = static_cast<double>(samples);
        double mean = 0.0;
        for (std::size_t i = 0; i < 4; ++i) {
          color[i] = coarse(sum[i] / n);
          mean += i < 3 ? (sum[i] / n) * (sum[i] / n) : 0.0;
        }
        // Premultiplied: no channel is above the alpha.
        for (std::size_t i = 0; i < 3; ++i) {
          color[i] = std::min(color[i], color[3]);
        }
        spread += squares - (mean * n);
        counted += samples * 3;
      }
    }
    // Rounded up, so that the shapes also show on a part that is nearly even: it
    // was covered, and that should be seen.
    const double busy = std::max(coarse(std::sqrt(std::max(spread, 0.0) / static_cast<double>(counted))), 255.0 / 15.0);

    const int step = std::max(1, static_cast<int>(grain / kPixelsPerGrain));
    Redaction out{
        .step = step,
        .width = (part.width + step - 1) / step,
        .height = (part.height + step - 1) / step,
        .pixels = {},
    };
    out.pixels.resize(static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height));

    const auto colorAt = [&](double x, double y) {
      const double u = std::clamp((x * columns / out.width) - 0.5, 0.0, columns - 1.0);
      const double v = std::clamp((y * rows / out.height) - 0.5, 0.0, rows - 1.0);
      const int c0 = static_cast<int>(u);
      const int r0 = static_cast<int>(v);
      const int c1 = std::min(c0 + 1, columns - 1);
      const int r1 = std::min(r0 + 1, rows - 1);
      const auto cellAt = [&](int c, int r) -> const Channels& {
        return colors[(static_cast<std::size_t>(r) * static_cast<std::size_t>(columns)) + static_cast<std::size_t>(c)];
      };
      Channels mixed{};
      for (std::size_t i = 0; i < 4; ++i) {
        mixed[i] = std::lerp(
            std::lerp(cellAt(c0, r0)[i], cellAt(c1, r0)[i], u - c0),
            std::lerp(cellAt(c0, r1)[i], cellAt(c1, r1)[i], u - c0), v - r0
        );
      }
      return mixed;
    };

    for (int y = 0; y < out.height; ++y) {
      for (int x = 0; x < out.width; ++x) {
        const Channels color = colorAt(x + 0.5, y + 0.5);
        // Wider than high, as a line of text is.
        const double u = x * step / (grain * 1.6);
        const double v = y * step / grain;
        const double shape = (0.85 * softNoise(u, v, seed)) + (0.15 * softNoise(u * 2.3, v * 2.3, ~seed));
        const double alpha = color[3];
        // Away from the end that is near, or white and black would swallow half
        // of it.
        const double light = (color[0] + color[1] + color[2]) / 3.0;
        const double room = light > alpha / 2.0 ? -std::abs(shape) : std::abs(shape);
        const double shift = kLoudness * busy * (light < 40.0 || light > alpha - 40.0 ? room : shape) * alpha / 255.0;
        std::uint32_t pixel = static_cast<std::uint32_t>(std::lround(alpha)) << 24U;
        for (std::size_t i = 0; i < 3; ++i) {
          pixel |= static_cast<std::uint32_t>(std::lround(std::clamp(color[i] + shift, 0.0, alpha))) << (8U * i);
        }
        out.pixels[(static_cast<std::size_t>(y) * static_cast<std::size_t>(out.width)) + static_cast<std::size_t>(x)] =
            pixel;
      }
    }
    return out;
  }

} // namespace markup
