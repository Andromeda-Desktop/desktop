#include "markup/annotation_frame.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <numbers>

namespace markup {
  namespace {

    // Straight color, 0 to 1.
    struct Pixel {
      float r = 0.0F;
      float g = 0.0F;
      float b = 0.0F;
      float a = 0.0F;
    };

    [[nodiscard]] Pixel over(const Pixel& below, const Pixel& above) {
      const float rest = below.a * (1.0F - above.a);
      const float a = above.a + rest;
      if (a <= 0.0F) {
        return {};
      }
      return {
          .r = ((above.r * above.a) + (below.r * rest)) / a,
          .g = ((above.g * above.a) + (below.g * rest)) / a,
          .b = ((above.b * above.a) + (below.b * rest)) / a,
          .a = a,
      };
    }

    // How far a point lies outside a rounded rectangle around the middle; negative
    // inside.
    [[nodiscard]] double distance(double x, double y, double halfWidth, double halfHeight, double corner) {
      const double dx = std::abs(x) - (halfWidth - corner);
      const double dy = std::abs(y) - (halfHeight - corner);
      return std::hypot(std::max(dx, 0.0), std::max(dy, 0.0)) + std::min(std::max(dx, dy), 0.0) - corner;
    }

    void store(std::uint8_t* out, const Pixel& pixel, float dither) {
      const auto byte = [](float value) { return static_cast<std::uint8_t>(std::clamp(value + 0.5F, 0.0F, 255.0F)); };
      out[0] = byte((pixel.r * 255.0F) + dither);
      out[1] = byte((pixel.g * 255.0F) + dither);
      out[2] = byte((pixel.b * 255.0F) + dither);
      out[3] = byte(pixel.a * 255.0F);
    }

    [[nodiscard]] Pixel pixelOf(const AnnotationColor& c) { return {.r = c.r, .g = c.g, .b = c.b, .a = c.a}; }

    [[nodiscard]] Pixel mix(const Pixel& from, const Pixel& to, float t) {
      return {
          .r = std::lerp(from.r, to.r, t),
          .g = std::lerp(from.g, to.g, t),
          .b = std::lerp(from.b, to.b, t),
          .a = std::lerp(from.a, to.a, t),
      };
    }

    // The background of a width x height picture at each pixel.
    class Backdrop {
    public:
      Backdrop(int width, int height, const FrameBackground& background)
          : m_width(static_cast<float>(width)), m_height(static_cast<float>(height)) {
        if (const auto* blend = std::get_if<BlendBackground>(&background)) {
          m_blends = true;
          m_from = pixelOf(blend->from);
          m_middle = pixelOf(blend->middle);
          m_to = pixelOf(blend->to);
        } else if (const auto* plain = std::get_if<PlainBackground>(&background)) {
          m_from = pixelOf(plain->color);
        }
      }

      [[nodiscard]] Pixel operator()(int x, int y) const {
        if (!m_blends) {
          return m_from;
        }
        const float t =
            (((static_cast<float>(x) + 0.5F) / m_width) + ((static_cast<float>(y) + 0.5F) / m_height)) / 2.0F;
        return t < 0.5F ? mix(m_from, m_middle, t * 2.0F) : mix(m_middle, m_to, (t * 2.0F) - 1.0F);
      }

      // 4 x 4 ordered dither, less than one step: a wide blend shows no bands.
      [[nodiscard]] float dither(int x, int y) const {
        constexpr std::array<std::array<float, 4>, 4> kPattern{
            {{-0.47F, 0.03F, -0.34F, 0.16F},
             {0.28F, -0.22F, 0.41F, -0.09F},
             {-0.28F, 0.22F, -0.41F, 0.09F},
             {0.47F, -0.03F, 0.34F, -0.16F}}
        };
        return m_blends ? kPattern[static_cast<std::size_t>(y & 3)][static_cast<std::size_t>(x & 3)] : 0.0F;
      }

    private:
      float m_width;
      float m_height;
      bool m_blends = false;
      Pixel m_from;
      Pixel m_middle;
      Pixel m_to;
    };

  } // namespace

  Picture paintBackground(int width, int height, const FrameBackground& background) {
    if (width <= 0 || height <= 0) {
      return {};
    }
    Picture out{.width = width, .height = height, .rgba = {}};
    out.rgba.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4U);
    const Backdrop backdrop(width, height, background);
    std::uint8_t* at = out.rgba.data();
    for (int y = 0; y < height; ++y) {
      for (int x = 0; x < width; ++x, at += 4) {
        store(at, backdrop(x, y), backdrop.dither(x, y));
      }
    }
    return out;
  }

  FrameLayout layoutFrame(int pictureWidth, int pictureHeight, const AnnotationFrame& frame) {
    const int space = std::max(0, static_cast<int>(std::lround(frame.space)));
    int width = pictureWidth + (2 * space);
    int height = pictureHeight + (2 * space);
    // The side that is too short for the shape grows.
    const auto grow = [&](std::int64_t across, std::int64_t down) {
      if (width * down < height * across) {
        width = static_cast<int>(((height * across) + down - 1) / down);
      } else {
        height = static_cast<int>(((width * down) + across - 1) / across);
      }
    };
    switch (frame.shape) {
    case FrameShape::AsIs:
      break;
    case FrameShape::Square:
      grow(1, 1);
      break;
    case FrameShape::FourThree:
      grow(4, 3);
      break;
    case FrameShape::SixteenNine:
      grow(16, 9);
      break;
    }
    return {.width = width, .height = height, .x = (width - pictureWidth) / 2, .y = (height - pictureHeight) / 2};
  }

  Picture applyFrame(const Picture& picture, const AnnotationFrame& frame) {
    const std::size_t rowBytes = static_cast<std::size_t>(std::max(picture.width, 0)) * 4U;
    if (picture.width <= 0
        || picture.height <= 0
        || picture.rgba.size() / rowBytes < static_cast<std::size_t>(picture.height)) {
      return {};
    }
    const FrameLayout layout = layoutFrame(picture.width, picture.height, frame);
    Picture out{.width = layout.width, .height = layout.height, .rgba = {}};
    out.rgba.resize(static_cast<std::size_t>(layout.width) * static_cast<std::size_t>(layout.height) * 4U);

    const double halfWidth = picture.width / 2.0;
    const double halfHeight = picture.height / 2.0;
    const double corner = std::clamp(frame.corner, 0.0, std::min(halfWidth, halfHeight));
    const double middleX = layout.x + halfWidth;
    const double middleY = layout.y + halfHeight;

    const Backdrop background(layout.width, layout.height, frame.background);

    // A blurred edge is a normal curve across it; `blur` is two of its
    // deviations, as in CSS. The corners of the shadow are rounder by the blur,
    // which is what blurring does to them.
    const double sigma = frame.shadow.has_value() ? std::max(frame.shadow->blur / 2.0, 0.25) : 1.0;
    const double shadowCorner = std::min(corner + sigma, std::min(halfWidth, halfHeight));
    const auto shadowAt = [&](double x, double y) {
      const double d = distance(x - middleX, y - middleY - frame.shadow->down, halfWidth, halfHeight, shadowCorner);
      return static_cast<float>(0.5 * std::erfc(d / (sigma * std::numbers::sqrt2)));
    };

    for (int y = 0; y < layout.height; ++y) {
      std::uint8_t* row = out.rgba.data() + (static_cast<std::size_t>(y) * static_cast<std::size_t>(layout.width) * 4U);
      const int inY = y - layout.y;
      const bool inRows = inY >= 0 && inY < picture.height;
      const std::uint8_t* source = inRows ? picture.rgba.data() + (static_cast<std::size_t>(inY) * rowBytes) : nullptr;
      for (int x = 0; x < layout.width; ++x) {
        const int inX = x - layout.x;
        const double px = x + 0.5;
        const double py = y + 0.5;
        float coverage = 0.0F;
        if (inRows && inX >= 0 && inX < picture.width) {
          const bool nearCorner =
              std::min(inX, picture.width - 1 - inX) < corner && std::min(inY, picture.height - 1 - inY) < corner;
          coverage = nearCorner
              ? static_cast<float>(
                    std::clamp(0.5 - distance(px - middleX, py - middleY, halfWidth, halfHeight, corner), 0.0, 1.0)
                )
              : 1.0F;
          const std::uint8_t* pixel = source + (static_cast<std::size_t>(inX) * 4U);
          if (coverage >= 1.0F && pixel[3] == 255) {
            std::memcpy(row + (static_cast<std::size_t>(x) * 4U), pixel, 4);
            continue;
          }
        }
        Pixel result = background(x, y);
        if (frame.shadow.has_value()) {
          Pixel shadow = pixelOf(frame.shadow->color);
          shadow.a *= shadowAt(px, py);
          result = over(result, shadow);
        }
        if (coverage > 0.0F) {
          const std::uint8_t* pixel = source + (static_cast<std::size_t>(inX) * 4U);
          result = over(
              result,
              Pixel{
                  .r = static_cast<float>(pixel[0]) / 255.0F,
                  .g = static_cast<float>(pixel[1]) / 255.0F,
                  .b = static_cast<float>(pixel[2]) / 255.0F,
                  .a = static_cast<float>(pixel[3]) / 255.0F * coverage,
              }
          );
        }
        store(
            row + (static_cast<std::size_t>(x) * 4U), result, background.dither(x, y)
        );
      }
    }
    return out;
  }

} // namespace markup
