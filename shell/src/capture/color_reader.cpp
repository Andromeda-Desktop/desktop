#include "capture/color_reader.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>

namespace capture {
  namespace {

    // wp_color_manager_v1. The compositor names no other pair (compositor/src/shell_link/still_capture.cpp).
    constexpr std::uint32_t kPrimariesSrgb = 1;
    constexpr std::uint32_t kPrimariesBt2020 = 6;
    constexpr std::uint32_t kTransferSrgb = 9;
    constexpr std::uint32_t kTransferPq = 11;

    constexpr std::uint32_t fourcc(const char (&name)[5]) {
      const auto byte = [&](int i) {
        return static_cast<std::uint32_t>(static_cast<unsigned char>(name[i])) << (8 * i);
      };
      return byte(0) | byte(1) | byte(2) | byte(3);
    }

    constexpr double kPqPeakNits = 10000.0;

    // Half an 8-bit step past black or white is still that color; ten-bit PQ rounds by less.
    constexpr double kEdge = 0.5 / 255.0;

    // SMPTE ST 2084, to nits.
    [[nodiscard]] double pqToNits(double value) {
      constexpr double kM1 = 2610.0 / 16384.0;
      constexpr double kM2 = 2523.0 / 4096.0 * 128.0;
      constexpr double kC1 = 3424.0 / 4096.0;
      constexpr double kC2 = 2413.0 / 4096.0 * 32.0;
      constexpr double kC3 = 2392.0 / 4096.0 * 32.0;
      const double root = std::pow(std::clamp(value, 0.0, 1.0), 1.0 / kM2);
      return kPqPeakNits * std::pow(std::max(root - kC1, 0.0) / (kC2 - (kC3 * root)), 1.0 / kM1);
    }

    [[nodiscard]] double nitsToPq(double nits) {
      constexpr double kM1 = 2610.0 / 16384.0;
      constexpr double kM2 = 2523.0 / 4096.0 * 128.0;
      constexpr double kC1 = 3424.0 / 4096.0;
      constexpr double kC2 = 2413.0 / 4096.0 * 32.0;
      constexpr double kC3 = 2392.0 / 4096.0 * 32.0;
      const double power = std::pow(nits / kPqPeakNits, kM1);
      return std::pow((kC1 + (kC2 * power)) / (1.0 + (kC3 * power)), kM2);
    }

    [[nodiscard]] double srgbToLinear(double value) {
      return value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
    }

    [[nodiscard]] double linearToSrgb(double value) {
      return value <= 0.0031308 ? value * 12.92 : (1.055 * std::pow(value, 1.0 / 2.4)) - 0.055;
    }

    // Encoded sRGB, which may lie outside 0 to 1, to the nearest color.
    [[nodiscard]] ReadColor nearest(const std::array<double, 3>& rgb) {
      const auto byte = [](double value) {
        return static_cast<std::uint8_t>(std::lround(std::clamp(value, 0.0, 1.0) * 255.0));
      };
      return ReadColor{
          .r = byte(rgb[0]),
          .g = byte(rgb[1]),
          .b = byte(rgb[2]),
          .exact = std::ranges::all_of(rgb, [](double value) { return value >= -kEdge && value <= 1.0 + kEdge; }),
      };
    }

    // Whether the compositor draws `color` as `pixel` on this HDR screen.
    [[nodiscard]] bool drawsAs(const ReadColor& color, const EncodedPixel& pixel, double sdrWhite) {
      // Half a ten-bit step, and the shader's own rounding.
      constexpr double kStep = 0.6 / 1023.0;
      const double r = srgbToLinear(color.r / 255.0) * sdrWhite;
      const double g = srgbToLinear(color.g / 255.0) * sdrWhite;
      const double b = srgbToLinear(color.b / 255.0) * sdrWhite;
      const auto same = [](double nits, float encoded) { return std::abs(nitsToPq(nits) - encoded) <= kStep; };
      return same((0.627404 * r) + (0.329283 * g) + (0.043313 * b), pixel.r)
          && same((0.069097 * r) + (0.919541 * g) + (0.011362 * b), pixel.g)
          && same((0.016391 * r) + (0.088013 * g) + (0.895595 * b), pixel.b);
    }

    // Ten bits cannot tell a channel of 0 from one of 10 beside a bright one, so #ff0000 would read as #ff0a00. Where a
    // color with more channels at 0 or 255 gives the very same pixel, it is that one: people pick pure colors far more
    // often than those beside them.
    [[nodiscard]] ReadColor pureWhereSame(const ReadColor& color, const EncodedPixel& pixel, double sdrWhite) {
      ReadColor best = color;
      int most = -1;
      const auto choices = [](std::uint8_t value) { return std::array<std::uint8_t, 3>{value, 0, 255}; };
      for (const std::uint8_t r : choices(color.r)) {
        for (const std::uint8_t g : choices(color.g)) {
          for (const std::uint8_t b : choices(color.b)) {
            const ReadColor pure{.r = r, .g = g, .b = b, .exact = true};
            const int ends =
                static_cast<int>(r % 255 == 0) + static_cast<int>(g % 255 == 0) + static_cast<int>(b % 255 == 0);
            if (ends > most && drawsAs(pure, pixel, sdrWhite)) {
              best = pure;
              most = ends;
            }
          }
        }
      }
      return best;
    }

  } // namespace

  std::optional<EncodedPixel> unpackPixel(std::uint32_t pixel, std::uint32_t drmFormat) {
    const auto channel = [pixel](unsigned shift, std::uint32_t mask) {
      return static_cast<float>((pixel >> shift) & mask) / static_cast<float>(mask);
    };
    constexpr std::uint32_t k8 = 0xFF;
    constexpr std::uint32_t k10 = 0x3FF;
    switch (drmFormat) {
    case fourcc("XR24"):
    case fourcc("AR24"):
      return EncodedPixel{.r = channel(16, k8), .g = channel(8, k8), .b = channel(0, k8)};
    case fourcc("XB24"):
    case fourcc("AB24"):
      return EncodedPixel{.r = channel(0, k8), .g = channel(8, k8), .b = channel(16, k8)};
    case fourcc("XR30"):
    case fourcc("AR30"):
      return EncodedPixel{.r = channel(20, k10), .g = channel(10, k10), .b = channel(0, k10)};
    case fourcc("XB30"):
    case fourcc("AB30"):
      return EncodedPixel{.r = channel(0, k10), .g = channel(10, k10), .b = channel(20, k10)};
    default:
      return std::nullopt;
    }
  }

  std::optional<ReadColor> readColor(const EncodedPixel& pixel, const PixelEncoding& encoding) {
    if (encoding.primaries == kPrimariesSrgb && encoding.transferFunction == kTransferSrgb) {
      return nearest({pixel.r, pixel.g, pixel.b});
    }
    if (encoding.primaries != kPrimariesBt2020 || encoding.transferFunction != kTransferPq || encoding.sdrWhite == 0) {
      return std::nullopt;
    }
    // The way back from what the compositor draws: an app's white is sdrWhite nits.
    const double r = pqToNits(pixel.r) / encoding.sdrWhite;
    const double g = pqToNits(pixel.g) / encoding.sdrWhite;
    const double b = pqToNits(pixel.b) / encoding.sdrWhite;
    // BT.2020 to sRGB primaries, both D65 (ITU-R BT.2087-0).
    const ReadColor color = nearest({
        linearToSrgb((1.660491 * r) - (0.587641 * g) - (0.072850 * b)),
        linearToSrgb((-0.124550 * r) + (1.132900 * g) - (0.008349 * b)),
        linearToSrgb((-0.018151 * r) - (0.100579 * g) + (1.118730 * b)),
    });
    return pureWhereSame(color, pixel, encoding.sdrWhite);
  }

  std::string hexText(const ReadColor& color) { return std::format("#{:02x}{:02x}{:02x}", color.r, color.g, color.b); }

  std::string rgbText(const ReadColor& color) { return std::format("rgb({}, {}, {})", color.r, color.g, color.b); }

  std::string hslText(const ReadColor& color) {
    const double r = color.r / 255.0;
    const double g = color.g / 255.0;
    const double b = color.b / 255.0;
    const auto [low, high] = std::minmax({r, g, b});
    const double range = high - low;
    const double lightness = (high + low) / 2.0;
    double hue = 0.0;
    double saturation = 0.0;
    if (range > 0.0) {
      saturation = range / (1.0 - std::abs((2.0 * lightness) - 1.0));
      if (high == r) {
        hue = std::fmod(((g - b) / range) + 6.0, 6.0);
      } else if (high == g) {
        hue = ((b - r) / range) + 2.0;
      } else {
        hue = ((r - g) / range) + 4.0;
      }
    }
    return std::format(
        "hsl({}, {}%, {}%)", std::lround(hue * 60.0) % 360, std::lround(saturation * 100.0),
        std::lround(lightness * 100.0)
    );
  }

} // namespace capture
