#include "render/core/color_profile.h"

#include "render/core/image_decoder.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <format>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include <zlib.h>

namespace {
  int g_failures = 0;

  void expect(bool ok, const std::string& what) {
    if (!ok) {
      std::println(stderr, "color_profile_test: FAIL: {}", what);
      ++g_failures;
    }
  }

  std::string be(std::uint64_t v, int bytes) {
    std::string out;
    for (int i = bytes - 1; i >= 0; --i) {
      out += static_cast<char>((v >> (8 * i)) & 0xff);
    }
    return out;
  }
  std::string fixed(double v) { return be(static_cast<std::uint32_t>(static_cast<std::int32_t>(std::lround(v * 65536.0))), 4); }

  using Primaries = std::array<std::array<double, 3>, 3>; // XYZ of red, green and blue under D50
  constexpr Primaries kP3{{{0.515121, 0.241196, -0.001053}, {0.291977, 0.692245, 0.041885}, {0.157104, 0.066574, 0.784073}}};
  constexpr Primaries kSrgb{{{0.436066, 0.222488, 0.013916}, {0.385147, 0.716873, 0.097076}, {0.143066, 0.060608, 0.714096}}};
  constexpr Primaries kAdobe{{{0.609741, 0.311111, 0.019470}, {0.205276, 0.625671, 0.060867}, {0.149185, 0.063217, 0.744568}}};

  // The curve of sRGB and Display P3, as phones write it.
  std::string srgbCurve() {
    return "para" + be(0, 4) + be(3, 2) + be(0, 2) + fixed(2.4) + fixed(1.0 / 1.055) + fixed(0.055 / 1.055) + fixed(1.0 / 12.92) + fixed(0.04045);
  }
  std::string gammaCurve(double gamma) { return "curv" + be(0, 4) + be(1, 4) + be(static_cast<std::uint64_t>(std::lround(gamma * 256)), 2) + be(0, 2); }

  std::string profile(const Primaries& primaries, const std::string& curve) {
    std::string table = be(6, 4);
    std::string data;
    const std::size_t start = 128 + 4 + 6 * 12;
    const auto add = [&](std::string_view name, const std::string& tag) {
      table += std::string(name) + be(start + data.size(), 4) + be(tag.size(), 4);
      data += tag;
    };
    constexpr std::array<std::string_view, 3> names{"r", "g", "b"};
    for (std::size_t c = 0; c < 3; ++c) {
      add(std::string(names[c]) + "XYZ", "XYZ " + be(0, 4) + fixed(primaries[c][0]) + fixed(primaries[c][1]) + fixed(primaries[c][2]));
      add(std::string(names[c]) + "TRC", curve);
    }
    std::string head(128, '\0');
    head.replace(16, 4, "RGB ");
    head.replace(20, 4, "XYZ ");
    return head + table + data;
  }
  std::span<const std::uint8_t> bytes(const std::string& s) { return {reinterpret_cast<const std::uint8_t*>(s.data()), s.size()}; }

  std::string shown(const ColorProfile& p, std::array<std::uint8_t, 3> rgb) {
    p.toSrgb(rgb, 3);
    return std::format("{},{},{}", rgb[0], rgb[1], rgb[2]);
  }

  std::string chunk(std::string_view type, const std::string& body) {
    const std::string named = std::string(type) + body;
    return be(body.size(), 4) + named + be(::crc32(0, reinterpret_cast<const Bytef*>(named.data()), static_cast<uInt>(named.size())), 4);
  }
  std::string packed(const std::string& raw) {
    std::string out(::compressBound(raw.size()), '\0');
    uLongf size = out.size();
    ::compress(reinterpret_cast<Bytef*>(out.data()), &size, reinterpret_cast<const Bytef*>(raw.data()), raw.size());
    out.resize(size);
    return out;
  }
  // One pixel with the colours of `icc`.
  std::string png(std::array<char, 3> rgb, const std::string& icc) {
    return "\x89PNG\r\n\x1a\n" + chunk("IHDR", be(1, 4) + be(1, 4) + std::string("\x08\x02\0\0\0", 5)) +
           (icc.empty() ? std::string() : chunk("iCCP", std::string("p\0\0", 3) + packed(icc))) +
           chunk("IDAT", packed(std::string(1, '\0') + std::string(rgb.begin(), rgb.end()))) + chunk("IEND", {});
  }
} // namespace

int main() {
  const std::string p3 = profile(kP3, srgbCurve());
  const auto phone = ColorProfile::parse(bytes(p3));
  expect(phone.has_value(), "a phone's Display P3 profile is read");
  if (phone) {
    expect(shown(*phone, {255, 255, 255}) == "255,255,255", "white stays white: " + shown(*phone, {255, 255, 255}));
    expect(shown(*phone, {0, 0, 0}) == "0,0,0", "black stays black");
    expect(shown(*phone, {128, 128, 128}) == "128,128,128", "grey stays grey: " + shown(*phone, {128, 128, 128}));
    // The strongest sRGB red is a weaker code in the wider range.
    expect(shown(*phone, {234, 51, 35}) == "255,0,0" || shown(*phone, {234, 51, 35}) == "255,1,0", "red comes back at full strength: " + shown(*phone, {234, 51, 35}));
    std::array<std::uint8_t, 4> pixel{234, 51, 35, 77};
    phone->toSrgb(pixel, 4);
    expect(pixel[3] == 77, "alpha stays");
  }
  const auto camera = ColorProfile::parse(bytes(profile(kAdobe, gammaCurve(2.19921875))));
  expect(camera && shown(*camera, {255, 255, 255}) == "255,255,255" && shown(*camera, {128, 128, 128}) == "129,129,129",
         "a camera's Adobe RGB profile keeps its greys neutral, on sRGB's curve");
  expect(!ColorProfile::parse(bytes(profile(kSrgb, srgbCurve()))), "an sRGB profile needs no work");

  // Through the decoder, as the apps read a file.
  const auto red = [](const std::string& file) {
    const auto image = decodeRasterImage(reinterpret_cast<const std::uint8_t*>(file.data()), file.size());
    return image ? static_cast<int>(image->pixels[0]) : -1;
  };
  const std::array<char, 3> code{static_cast<char>(200), 60, 40};
  expect(red(png(code, {})) == 200, "a photo without a profile is shown as it is");
  expect(red(png(code, p3)) > 210, std::format("a photo with one is shown in its real colours: {}", red(png(code, p3))));

  // Every cut and every bent byte gives a profile or none, without a read past the end.
  for (std::size_t i = 0; i < p3.size(); ++i) {
    std::string bent = p3;
    bent[i] = static_cast<char>(0xff);
    if (const auto p = ColorProfile::parse(bytes(bent))) {
      (void)shown(*p, {255, 0, 128});
    }
    (void)ColorProfile::parse(bytes(p3.substr(0, i)));
    const std::string file = png(code, p3).substr(0, i);
    (void)embeddedProfile(reinterpret_cast<const std::uint8_t*>(file.data()), file.size());
  }
  if (g_failures == 0) {
    std::println("color_profile_test: ok");
  }
  return g_failures == 0 ? 0 : 1;
}
