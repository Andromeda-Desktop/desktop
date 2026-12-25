#include "markup/annotation_redact.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <utility>

namespace markup {
  namespace {

    // Enough to know a color of the edge; more only costs time.
    constexpr int kSamplesPerSide = 32;
    // How far out the colors are read, of a cell.
    constexpr double kRing = 0.25;
    // Soft shapes are drawn with this many pixels a grain and enlarged.
    constexpr double kPixelsPerGrain = 4.0;
    // How far the shapes go from the color, 0 to 255: about as text does when it is blurred.
    constexpr double kLoudness = 36.0;

    using Channels = std::array<double, 4>; // b, g, r, a, 0 to 255

    [[nodiscard]] Channels channelsOf(std::uint32_t pixel) {
      return {
          static_cast<double>(pixel & 0xFFU),
          static_cast<double>((pixel >> 8U) & 0xFFU),
          static_cast<double>((pixel >> 16U) & 0xFFU),
          static_cast<double>(pixel >> 24U),
      };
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

  Redaction redact(
      const ArgbView& picture, PixelRect part, double grain, double cell, std::uint32_t seed, PixelRect shown,
      std::span<const PixelRect> covered
  ) {
    if (picture.pixels == nullptr
        || std::min(part.x + part.width, picture.width) <= std::max(part.x, 0)
        || std::min(part.y + part.height, picture.height) <= std::max(part.y, 0)) {
      return {};
    }
    grain = std::max(grain, 2.0);
    cell = std::max(cell, grain);

    const auto inside = [](const PixelRect& r, int x, int y) {
      return x >= r.x && y >= r.y && x < r.x + r.width && y < r.y + r.height;
    };
    const auto readable = [&](int x, int y) {
      return inside({.x = 0, .y = 0, .width = picture.width, .height = picture.height}, x, y)
          && inside(shown, x, y)
          && !inside(part, x, y)
          && std::ranges::none_of(covered, [&](const PixelRect& other) { return inside(other, x, y); });
    };

    // The colors along each edge, from the pixels outside it. An edge without any (at the end of the picture) has none.
    struct Edge {
      std::vector<std::optional<Channels>> colors;
      bool any = false;
    };
    const int ring = std::max(2, static_cast<int>(cell * kRing));
    const auto edge = [&](bool across, bool far) {
      const int length = across ? part.width : part.height;
      const int count = std::max(1, static_cast<int>(length / cell));
      Edge out{.colors = std::vector<std::optional<Channels>>(static_cast<std::size_t>(count))};
      for (int i = 0; i < count; ++i) {
        const int from = static_cast<int>(static_cast<std::int64_t>(length) * i / count);
        const int to = std::max(from + 1, static_cast<int>(static_cast<std::int64_t>(length) * (i + 1) / count));
        const int skipAlong = std::max(1, (to - from) / kSamplesPerSide);
        const int skipOut = std::max(1, ring / kSamplesPerSide);
        Channels sum{};
        double samples = 0.0;
        for (int along = from; along < to; along += skipAlong) {
          for (int away = 0; away < ring; away += skipOut) {
            const int x = across ? part.x + along : (far ? part.x + part.width + away : part.x - 1 - away);
            const int y = across ? (far ? part.y + part.height + away : part.y - 1 - away) : part.y + along;
            if (!readable(x, y)) {
              continue;
            }
            const Channels c = channelsOf(picture.pixels[(static_cast<std::ptrdiff_t>(y) * picture.stride) + x]);
            for (std::size_t k = 0; k < 4; ++k) {
              sum[k] += c[k];
            }
            samples += 1.0;
          }
        }
        if (samples > 0.0) {
          for (double& v : sum) {
            v /= samples;
          }
          out.colors[static_cast<std::size_t>(i)] = sum;
          out.any = true;
        }
      }
      return out;
    };
    const std::array edges{edge(true, false), edge(true, true), edge(false, false), edge(false, true)};
    constexpr Channels kUnknown{128.0, 128.0, 128.0, 255.0};

    const int step = std::max(1, static_cast<int>(grain / kPixelsPerGrain));
    Redaction out{
        .step = step,
        .width = (part.width + step - 1) / step,
        .height = (part.height + step - 1) / step,
        .pixels = {},
    };
    out.pixels.resize(static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height));

    // The color of an edge at 0 to 1 along it, soft between its cells; its weight is less where a cell is missing.
    const auto along = [](const Edge& side, double at, Channels& color) {
      const auto count = static_cast<double>(side.colors.size());
      const double u = std::clamp((at * count) - 0.5, 0.0, count - 1.0);
      const auto first = static_cast<std::size_t>(u);
      const std::size_t second = std::min(first + 1, side.colors.size() - 1);
      const double t = u - static_cast<double>(first);
      double weight = 0.0;
      color = {};
      for (const auto& [index, share] : {std::pair{first, 1.0 - t}, std::pair{second, t}}) {
        if (const auto& cellColor = side.colors[index]) {
          for (std::size_t k = 0; k < 4; ++k) {
            color[k] += share * (*cellColor)[k];
          }
          weight += share;
        }
      }
      return weight;
    };
    // The nearer an edge, the more of its color.
    const auto colorAt = [&](double u, double v) {
      const std::array places{u, u, v, v};
      const std::array distances{
          v * part.height,
          (1.0 - v) * part.height,
          u * part.width,
          (1.0 - u) * part.width,
      };
      Channels mixed{};
      double total = 0.0;
      for (std::size_t i = 0; i < edges.size(); ++i) {
        if (!edges[i].any) {
          continue;
        }
        Channels color;
        const double seen = along(edges[i], places[i], color);
        const double near = 1.0 / (distances[i] + (grain / 2.0));
        for (std::size_t k = 0; k < 4; ++k) {
          mixed[k] += near * color[k];
        }
        total += near * seen;
      }
      if (total <= 0.0) {
        return kUnknown;
      }
      for (double& value : mixed) {
        value /= total;
      }
      return mixed;
    };

    for (int y = 0; y < out.height; ++y) {
      for (int x = 0; x < out.width; ++x) {
        const Channels color = colorAt((x + 0.5) / out.width, (y + 0.5) / out.height);
        // Wider than high, as a line of text is.
        const double u = x * step / (grain * 1.6);
        const double v = y * step / grain;
        const double shape = (0.85 * softNoise(u, v, seed)) + (0.15 * softNoise(u * 2.3, v * 2.3, ~seed));
        const double alpha = color[3];
        // Away from the end that is near, or white and black would swallow half
        // of it.
        const double light = (color[0] + color[1] + color[2]) / 3.0;
        const double room = light > alpha / 2.0 ? -std::abs(shape) : std::abs(shape);
        const double shift = kLoudness * (light < 40.0 || light > alpha - 40.0 ? room * 1.6 : shape) * alpha / 255.0;
        std::uint32_t pixel = static_cast<std::uint32_t>(std::lround(alpha)) << 24U;
        for (std::size_t i = 0; i < 3; ++i) {
          pixel |= static_cast<std::uint32_t>(std::lround(std::clamp(color[i] + shift, 0.0, std::floor(alpha))))
              << (8U * i);
        }
        out.pixels[(static_cast<std::size_t>(y) * static_cast<std::size_t>(out.width)) + static_cast<std::size_t>(x)] =
            pixel;
      }
    }
    return out;
  }

} // namespace markup
