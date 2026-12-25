#include "render/core/picture_compose.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace picture {

  namespace {

    struct Colour {
      float r = 0.0F;
      float g = 0.0F;
      float b = 0.0F;
      float a = 0.0F;
    };

    Colour fetch(const Pixels& pixels, int x, int y) noexcept {
      const std::uint8_t* at = pixels.data + static_cast<std::size_t>(y) * pixels.stride + static_cast<std::size_t>(x) * 4U;
      constexpr float kByte = 1.0F / 255.0F;
      constexpr float kTen = 1.0F / 1023.0F;
      constexpr float kTwo = 1.0F / 3.0F;
      std::uint32_t word = 0;
      std::memcpy(&word, at, sizeof(word));
      const float low = static_cast<float>(word & 1023U) * kTen;
      const float middle = static_cast<float>((word >> 10U) & 1023U) * kTen;
      const float high = static_cast<float>((word >> 20U) & 1023U) * kTen;
      switch (pixels.order) {
      case PixelOrder::Bgra8:
        return {at[2] * kByte, at[1] * kByte, at[0] * kByte, at[3] * kByte};
      case PixelOrder::Rgba8:
        return {at[0] * kByte, at[1] * kByte, at[2] * kByte, at[3] * kByte};
      case PixelOrder::Bgra1010102:
        return {high, middle, low, static_cast<float>(word >> 30U) * kTwo};
      case PixelOrder::Rgba1010102:
        return {low, middle, high, static_cast<float>(word >> 30U) * kTwo};
      }
      return {};
    }

    // Every 10-bit code has an entry of its own.
    constexpr std::size_t kPqSteps = 1023 * 4 + 1;
    constexpr std::size_t kCurveSteps = 4096;

    // ST 2084: from a code 0..1 to cd/m2.
    const std::array<float, kPqSteps>& pqTable() {
      static const auto table = [] {
        std::array<float, kPqSteps> values{};
        for (std::size_t i = 0; i < kPqSteps; ++i) {
          const double code = static_cast<double>(i) / (kPqSteps - 1);
          const double root = std::pow(code, 1.0 / 78.84375);
          const double ratio = std::max(root - 0.8359375, 0.0) / (18.8515625 - 18.6875 * root);
          values[i] = static_cast<float>(std::pow(ratio, 1.0 / 0.1593017578125) * 10000.0);
        }
        return values;
      }();
      return table;
    }

    // A curve's code for a light 0..1, indexed by the light's square root: both curves are near linear in that, so
    // their steep start is resolved.
    using CurveTable = std::array<float, kCurveSteps>;

    CurveTable curveTable(SdrCurve curve) {
      CurveTable values{};
      for (std::size_t i = 0; i < kCurveSteps; ++i) {
        const double root = static_cast<double>(i) / (kCurveSteps - 1);
        const double linear = root * root;
        values[i] = static_cast<float>(
            curve == SdrCurve::Gamma22 ? std::pow(linear, 1.0 / 2.2)
                : linear <= 0.0031308  ? 12.92 * linear
                                       : 1.055 * std::pow(linear, 1.0 / 2.4) - 0.055
        );
      }
      return values;
    }

    const CurveTable& encodeTable(SdrCurve curve) {
      static const CurveTable srgb = curveTable(SdrCurve::Srgb);
      static const CurveTable gamma22 = curveTable(SdrCurve::Gamma22);
      return curve == SdrCurve::Gamma22 ? gamma22 : srgb;
    }

    // The sRGB codes a PQ sample was composited from.
    Colour pqToSrgb(const Colour& in, const Source& source) noexcept {
      const auto nits = [](float code) {
        return pqTable()[static_cast<std::size_t>(std::clamp(code, 0.0F, 1.0F) * (kPqSteps - 1) + 0.5F)];
      };
      const float r = nits(in.r) / source.sdrWhite;
      const float g = nits(in.g) / source.sdrWhite;
      const float b = nits(in.b) / source.sdrWhite;
      const CurveTable& table = encodeTable(source.sdrCurve);
      const auto encode = [&table](float linear) {
        return table[static_cast<std::size_t>(std::sqrt(std::clamp(linear, 0.0F, 1.0F)) * (kCurveSteps - 1) + 0.5F)];
      };
      // BT.2020 to BT.709 primaries.
      return {
          encode(1.6605F * r - 0.5876F * g - 0.0728F * b),
          encode(-0.1246F * r + 1.1329F * g - 0.0083F * b),
          encode(-0.0182F * r - 0.1006F * g + 1.1187F * b),
          in.a,
      };
    }

    // `x` and `y` are in buffer pixels, with pixel centres at halves.
    Colour sample(const Source& source, const Pixels& pixels, double x, double y, bool exact) noexcept {
      const auto column = [&](int value) { return std::clamp(value, 0, source.width - 1); };
      const auto row = [&](int value) { return std::clamp(value, 0, source.height - 1); };
      if (exact) {
        return fetch(pixels, column(static_cast<int>(std::floor(x))), row(static_cast<int>(std::floor(y))));
      }
      const double left = std::floor(x - 0.5);
      const double top = std::floor(y - 0.5);
      const float fx = static_cast<float>(x - 0.5 - left);
      const float fy = static_cast<float>(y - 0.5 - top);
      const int x0 = column(static_cast<int>(left));
      const int x1 = column(static_cast<int>(left) + 1);
      const int y0 = row(static_cast<int>(top));
      const int y1 = row(static_cast<int>(top) + 1);
      const Colour corners[] = {
          fetch(pixels, x0, y0), fetch(pixels, x1, y0), fetch(pixels, x0, y1), fetch(pixels, x1, y1)
      };
      const float weights[] = {(1.0F - fx) * (1.0F - fy), fx * (1.0F - fy), (1.0F - fx) * fy, fx * fy};
      Colour out;
      for (std::size_t i = 0; i < 4; ++i) {
        out.r += corners[i].r * weights[i];
        out.g += corners[i].g * weights[i];
        out.b += corners[i].b * weights[i];
        out.a += corners[i].a * weights[i];
      }
      return out;
    }

    void drawLayer(const Layout& layout, const Layer& layer, const Source& source, const Pixels& pixels, std::uint8_t* rgba) {
      const Box& part = layer.part;
      const Box& target = layer.target;
      if (source.width <= 0 || source.height <= 0 || part.width <= 0 || part.height <= 0 || target.width <= 0
          || target.height <= 0 || pixels.data == nullptr) {
        return;
      }
      const bool exact = part.width == target.width && part.height == target.height;
      const int left = std::max(target.x, 0);
      const int top = std::max(target.y, 0);
      const int right = std::min(target.x + target.width, layout.width);
      const int bottom = std::min(target.y + target.height, layout.height);
      const double stepU = static_cast<double>(part.width) / target.width / source.uprightWidth();
      const double stepV = static_cast<double>(part.height) / target.height / source.uprightHeight();
      const double firstU = static_cast<double>(part.x) / source.uprightWidth();
      const double firstV = static_cast<double>(part.y) / source.uprightHeight();
      for (int y = top; y < bottom; ++y) {
        const double v = firstV + (y - target.y + 0.5) * stepV;
        std::uint8_t* out = rgba + (static_cast<std::size_t>(y) * static_cast<std::size_t>(layout.width) + left) * 4U;
        for (int x = left; x < right; ++x, out += 4) {
          const double u = firstU + (x - target.x + 0.5) * stepU;
          const auto at = bufferPosition(source.transform, u, v);
          Colour colour = sample(source, pixels, at[0] * source.width, at[1] * source.height, exact);
          if (source.alpha == Alpha::Opaque) {
            colour.a = 1.0F;
          } else if (source.alpha == Alpha::Straight) {
            colour.r *= colour.a;
            colour.g *= colour.a;
            colour.b *= colour.a;
          }
          if (source.encoding == Encoding::Pq) {
            colour = pqToSrgb(colour, source);
          }
          const float under = 1.0F - colour.a;
          const float channels[] = {colour.r, colour.g, colour.b, colour.a};
          for (std::size_t c = 0; c < 4; ++c) {
            out[c] = static_cast<std::uint8_t>(std::min(channels[c] * 255.0F + out[c] * under + 0.5F, 255.0F));
          }
        }
      }
    }

  } // namespace

  std::array<double, 2> bufferPosition(std::int32_t transform, double u, double v) noexcept {
    // The values of wl_output.transform, in order.
    switch (transform) {
    case 1:
      return {v, 1.0 - u};
    case 2:
      return {1.0 - u, 1.0 - v};
    case 3:
      return {1.0 - v, u};
    case 4:
      return {1.0 - u, v};
    case 5:
      return {v, u};
    case 6:
      return {u, 1.0 - v};
    case 7:
      return {1.0 - v, 1.0 - u};
    default:
      return {u, v};
    }
  }

  void composeCpu(
      const Layout& layout, std::span<const Source> sources, std::span<const Pixels> pixels, std::span<std::uint8_t> rgba
  ) {
    std::ranges::fill(rgba, std::uint8_t{0});
    for (const Layer& layer : layout.layers) {
      drawLayer(layout, layer, sources[layer.source], pixels[layer.source], rgba.data());
    }
  }

  void unpremultiply(std::span<std::uint8_t> rgba) noexcept {
    for (std::size_t i = 0; i + 3 < rgba.size(); i += 4) {
      const unsigned alpha = rgba[i + 3];
      if (alpha == 0 || alpha == 255) {
        continue;
      }
      for (std::size_t c = 0; c < 3; ++c) {
        rgba[i + c] = static_cast<std::uint8_t>(std::min((rgba[i + c] * 255U + alpha / 2U) / alpha, 255U));
      }
    }
  }

} // namespace picture
