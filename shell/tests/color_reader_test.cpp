// The color reader against the compositor's own way of drawing sRGB on an HDR screen (andromedafx tex.frag and
// output.frag), rounded to the ten bits of the screen's buffer.
#include "capture/color_reader.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <format>
#include <print>
#include <string>

using namespace capture;

namespace {

  int g_failures = 0;

  void check(bool ok, const std::string& what) {
    if (!ok) {
      ++g_failures;
      if (g_failures <= 20) {
        std::println(stderr, "FAIL {}", what);
      }
    }
  }

  // drm_fourcc.h: XR24, XB24, XR30, XB30, NV12.
  constexpr std::uint32_t kXrgb8888 = 0x34325258;
  constexpr std::uint32_t kXbgr8888 = 0x34324258;
  constexpr std::uint32_t kXrgb2101010 = 0x30335258;
  constexpr std::uint32_t kXbgr2101010 = 0x30334258;
  constexpr std::uint32_t kNv12 = 0x3231564E;

  constexpr PixelEncoding kSdr{.primaries = 1, .transferFunction = 9, .sdrWhite = 0};

  double srgbToLinear(double x) { return x > 0.04045 ? std::pow((x + 0.055) / 1.055, 2.4) : x / 12.92; }

  double nitsToPq(double nits) {
    const double y = std::pow(std::max(nits, 0.0) / 10000.0, 0.1593017578125);
    return std::pow((0.8359375 + (18.8515625 * y)) / (1.0 + (18.6875 * y)), 78.84375);
  }

  // Linear sRGB, 1 = white, as XBGR2101010.
  std::uint32_t drawnHdr(const std::array<double, 3>& linear, double white) {
    const auto& [r, g, b] = linear;
    const std::array<double, 3> wide{
        (0.627404 * r) + (0.329283 * g) + (0.043313 * b),
        (0.069097 * r) + (0.919541 * g) + (0.011362 * b),
        (0.016391 * r) + (0.088013 * g) + (0.895595 * b),
    };
    std::uint32_t pixel = 0;
    for (std::size_t i = 0; i < 3; ++i) {
      pixel |= static_cast<std::uint32_t>(std::lround(nitsToPq(wide[i] * white) * 1023.0)) << (10 * i);
    }
    return pixel;
  }

  ReadColor readHdr(const std::array<double, 3>& linear, std::uint32_t white) {
    const auto pixel = unpackPixel(drawnHdr(linear, white), kXbgr2101010);
    const auto color = readColor(*pixel, {.primaries = 6, .transferFunction = 11, .sdrWhite = white});
    check(color.has_value(), "the HDR encoding is known");
    return color.value_or(ReadColor{});
  }

  void testSdr() {
    for (int value = 0; value < 256; ++value) {
      const auto v = static_cast<std::uint32_t>(value);
      const auto pixel = unpackPixel(0xFF000000U | (v << 16) | ((255 - v) << 8) | (v / 2), kXrgb8888);
      const auto color = readColor(*pixel, kSdr);
      check(
          color
              == ReadColor{.r = static_cast<std::uint8_t>(v), .g = static_cast<std::uint8_t>(255 - v), .b = static_cast<std::uint8_t>(v / 2), .exact = true},
          std::format("SDR is read unchanged, {}", value)
      );
    }
    const auto swapped = unpackPixel(0x00336699U, kXbgr8888);
    check(hexText(*readColor(*swapped, kSdr)) == "#996633", "blue first");
    const auto deep = unpackPixel((1023U << 20) | (512U << 10), kXrgb2101010);
    check(hexText(*readColor(*deep, kSdr)) == "#ff8000", "ten bits, red first");
    check(!unpackPixel(0, kNv12).has_value(), "a video format has no such pixel");
    check(!readColor({}, {.primaries = 9, .transferFunction = 9, .sdrWhite = 0}).has_value(), "unknown primaries");
    check(!readColor({}, {.primaries = 6, .transferFunction = 11, .sdrWhite = 0}).has_value(), "HDR without its white");
  }

  void testHdr() {
    for (const std::uint32_t white : {80U, 203U, 400U, 1000U}) {
      int most = 0;
      for (int r = 0; r < 256; r += 15) {
        for (int g = 0; g < 256; g += 15) {
          for (int b = 0; b < 256; b += 15) {
            const ReadColor color =
                readHdr({srgbToLinear(r / 255.0), srgbToLinear(g / 255.0), srgbToLinear(b / 255.0)}, white);
            most = std::max({most, std::abs(color.r - r), std::abs(color.g - g), std::abs(color.b - b)});
          }
        }
      }
      for (int corner = 0; corner < 8; ++corner) {
        const std::array<double, 3> pure{corner & 1 ? 1.0 : 0.0, corner & 2 ? 1.0 : 0.0, corner & 4 ? 1.0 : 0.0};
        const ReadColor expected{
            .r = static_cast<std::uint8_t>(pure[0] * 255),
            .g = static_cast<std::uint8_t>(pure[1] * 255),
            .b = static_cast<std::uint8_t>(pure[2] * 255),
        };
        const ReadColor color = readHdr(pure, white);
        check(color == expected, std::format("{} at {} nits, read {}", hexText(expected), white, hexText(color)));
      }
      // A dark channel beside a bright one: what ten bits lose.
      check(most <= 18, std::format("{} off at {} nits", most, white));
      std::println("SDR white {} nits: at most {} of 255 off", white, most);
      for (int v = 0; v < 256; ++v) {
        const double linear = srgbToLinear(v / 255.0);
        const ReadColor color = readHdr({linear, linear, linear}, white);
        check(color.exact, "a grey is inside sRGB");
        check(
            std::abs(color.r - v) <= 1 && color.r == color.g && color.g == color.b,
            std::format("grey {} at {} nits", v, white)
        );
      }
    }
    const ReadColor highlight = readHdr({4.0, 4.0, 4.0}, 203);
    check(!highlight.exact && hexText(highlight) == "#ffffff", "a highlight four times as bright as white");
    // BT.2020 green: outside sRGB.
    const auto green = readColor(
        {.r = 0.0F, .g = static_cast<float>(nitsToPq(203.0)), .b = 0.0F},
        {.primaries = 6, .transferFunction = 11, .sdrWhite = 203}
    );
    check(green.has_value() && !green->exact && hexText(*green) == "#00ff00", "a green that sRGB cannot say");
  }

  void testText() {
    struct Case {
      ReadColor color;
      std::string hex, rgb, hsl;
    };
    const std::array cases{
        Case{{0x33, 0x66, 0xCC}, "#3366cc", "rgb(51, 102, 204)", "hsl(220, 60%, 50%)"},
        Case{{0, 0, 0}, "#000000", "rgb(0, 0, 0)", "hsl(0, 0%, 0%)"},
        Case{{255, 255, 255}, "#ffffff", "rgb(255, 255, 255)", "hsl(0, 0%, 100%)"},
        Case{{128, 128, 128}, "#808080", "rgb(128, 128, 128)", "hsl(0, 0%, 50%)"},
        Case{{255, 0, 0}, "#ff0000", "rgb(255, 0, 0)", "hsl(0, 100%, 50%)"},
        Case{{0, 255, 0}, "#00ff00", "rgb(0, 255, 0)", "hsl(120, 100%, 50%)"},
        Case{{0, 0, 255}, "#0000ff", "rgb(0, 0, 255)", "hsl(240, 100%, 50%)"},
        // The hue rounds up to a whole turn, which is 0.
        Case{{255, 0, 1}, "#ff0001", "rgb(255, 0, 1)", "hsl(0, 100%, 50%)"},
        Case{{1, 1, 2}, "#010102", "rgb(1, 1, 2)", "hsl(240, 33%, 1%)"},
    };
    for (const Case& c : cases) {
      check(hexText(c.color) == c.hex, c.hex);
      check(rgbText(c.color) == c.rgb, c.rgb);
      check(hslText(c.color) == c.hsl, std::format("{} is {}, read {}", c.hex, c.hsl, hslText(c.color)));
    }
  }

} // namespace

int main() {
  testSdr();
  testHdr();
  testText();
  if (g_failures == 0) {
    std::println("color reader: all passed");
  }
  return g_failures == 0 ? 0 : 1;
}
