#include "render/core/color_profile.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string_view>
#include <zlib.h>

namespace {
  using Bytes = std::span<const std::uint8_t>;

  constexpr std::size_t kMaxProfile = 4 * 1024 * 1024; // a table profile of a printer is about 2 MB
  constexpr int kLightBits = 14;                        // light 0..1 as 0..16384
  constexpr std::int32_t kLightOne = 1 << kLightBits;
  constexpr int kMatrixBits = 13;
  // XYZ under D50 (what profiles use) to linear sRGB.
  constexpr std::array<std::array<double, 3>, 3> kFromXyz{{{3.1338561, -1.6168667, -0.4906146},
                                                           {-0.9787684, 1.9161415, 0.0334540},
                                                           {0.0719453, -0.2289914, 1.4052427}}};

  std::uint32_t be32(Bytes d, std::size_t at) {
    return at + 4 > d.size() ? 0
                             : (static_cast<std::uint32_t>(d[at]) << 24) | (static_cast<std::uint32_t>(d[at + 1]) << 16) |
            (static_cast<std::uint32_t>(d[at + 2]) << 8) | d[at + 3];
  }
  std::uint32_t le32(Bytes d, std::size_t at) {
    return at + 4 > d.size() ? 0
                             : (static_cast<std::uint32_t>(d[at + 3]) << 24) | (static_cast<std::uint32_t>(d[at + 2]) << 16) |
            (static_cast<std::uint32_t>(d[at + 1]) << 8) | d[at];
  }
  bool named(Bytes d, std::size_t at, std::string_view name) {
    return at + name.size() <= d.size() && std::memcmp(d.data() + at, name.data(), name.size()) == 0;
  }
  double fixed(Bytes d, std::size_t at) { return static_cast<std::int32_t>(be32(d, at)) / 65536.0; }

  double srgbToLight(double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); }
  double lightToSrgb(double v) { return v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(v, 1.0 / 2.4) - 0.055; }

  // JPEG: APP2 segments "ICC_PROFILE\0", number, count; a large profile spans several, in any order.
  std::vector<std::uint8_t> jpegProfile(Bytes d) {
    constexpr std::string_view kHead("ICC_PROFILE\0", 12);
    std::array<Bytes, 256> parts{};
    std::size_t count = 0;
    for (std::size_t at = 2; at + 4 <= d.size() && d[at] == 0xff;) {
      const std::uint8_t marker = d[at + 1];
      if (marker == 0xff) { // a fill byte
        ++at;
        continue;
      }
      if (marker == 0xda || marker == 0xd9) {
        break;
      }
      const std::size_t length = (static_cast<std::size_t>(d[at + 2]) << 8) | d[at + 3];
      if (length < 2 || at + 2 + length > d.size()) {
        break;
      }
      const Bytes body = d.subspan(at + 4, length - 2);
      if (marker == 0xe2 && named(body, 0, kHead) && body.size() > kHead.size() + 2) {
        parts[body[kHead.size()]] = body.subspan(kHead.size() + 2);
        count = body[kHead.size() + 1];
      }
      at += 2 + length;
    }
    std::vector<std::uint8_t> out;
    for (std::size_t i = 1; i <= count; ++i) {
      if (parts[i].empty()) {
        return {};
      }
      out.insert(out.end(), parts[i].begin(), parts[i].end());
    }
    return out;
  }

  // PNG: iCCP holds a name, a zero, the method and a zlib stream.
  std::vector<std::uint8_t> pngProfile(Bytes d) {
    for (std::size_t at = 8; at + 12 <= d.size();) {
      const std::size_t length = be32(d, at);
      if (length > d.size() - at - 12 || named(d, at + 4, "IDAT")) {
        return {};
      }
      if (named(d, at + 4, "iCCP")) {
        const Bytes body = d.subspan(at + 8, length);
        const auto zero = std::ranges::find(body, std::uint8_t{0});
        const auto packed = static_cast<std::size_t>(zero - body.begin()) + 2;
        if (packed >= body.size()) {
          return {};
        }
        std::vector<std::uint8_t> out(kMaxProfile);
        uLongf size = out.size();
        if (::uncompress(out.data(), &size, body.data() + packed, static_cast<uLong>(body.size() - packed)) != Z_OK) {
          return {};
        }
        out.resize(size);
        return out;
      }
      at += 12 + length;
    }
    return {};
  }

  std::vector<std::uint8_t> webpProfile(Bytes d) {
    for (std::size_t at = 12; at + 8 <= d.size();) {
      const std::size_t length = le32(d, at + 4);
      if (length > d.size() - at - 8) {
        return {};
      }
      if (named(d, at, "ICCP")) {
        const Bytes body = d.subspan(at + 8, length);
        return {body.begin(), body.end()};
      }
      at += 8 + length + (length & 1);
    }
    return {};
  }

  // The curve of one channel: light per code. False for a kind this does not know.
  bool readCurve(Bytes tag, std::array<std::int32_t, 256>& out) {
    const auto fill = [&out](auto&& light) {
      for (std::size_t i = 0; i < out.size(); ++i) {
        const double v = light(static_cast<double>(i) / 255.0);
        if (!std::isfinite(v)) {
          return false;
        }
        out[i] = static_cast<std::int32_t>(std::lround(std::clamp(v, 0.0, 1.0) * kLightOne));
      }
      return true;
    };
    if (named(tag, 0, "curv") && tag.size() >= 12) {
      const std::size_t count = be32(tag, 8);
      const auto u16 = [&](std::size_t i) { return static_cast<double>((tag[12 + i * 2] << 8) | tag[13 + i * 2]); };
      if (count > (tag.size() - 12) / 2) {
        return false;
      }
      if (count == 0) {
        return fill([](double v) { return v; });
      }
      if (count == 1) {
        const double gamma = u16(0) / 256.0;
        return fill([gamma](double v) { return std::pow(v, gamma); });
      }
      return fill([&](double v) {
        const double at = v * static_cast<double>(count - 1);
        const auto low = std::min(static_cast<std::size_t>(at), count - 2);
        const double part = at - static_cast<double>(low);
        return (u16(low) * (1.0 - part) + u16(low + 1) * part) / 65535.0;
      });
    }
    if (named(tag, 0, "para") && tag.size() >= 12) {
      static constexpr std::array<std::size_t, 5> kCounts{1, 3, 4, 5, 7};
      const std::size_t kind = (static_cast<std::size_t>(tag[8]) << 8) | tag[9];
      if (kind >= kCounts.size() || tag.size() < 12 + kCounts[kind] * 4) {
        return false;
      }
      std::array<double, 7> p{}; // g a b c d e f
      for (std::size_t i = 0; i < kCounts[kind]; ++i) {
        p[i] = fixed(tag, 12 + i * 4);
      }
      const auto [g, a, b, c, d, e, f] = p;
      switch (kind) {
      case 0: return fill([=](double v) { return std::pow(v, g); });
      case 1: return a != 0.0 && fill([=](double v) { return v >= -b / a ? std::pow(a * v + b, g) : 0.0; });
      case 2: return a != 0.0 && fill([=](double v) { return v >= -b / a ? std::pow(a * v + b, g) + c : c; });
      case 3: return fill([=](double v) { return v >= d ? std::pow(a * v + b, g) : c * v; });
      default: return fill([=](double v) { return v >= d ? std::pow(a * v + b, g) + e : c * v + f; });
      }
    }
    return false;
  }

  // Light 0..16384 to an 8-bit sRGB code.
  const std::array<std::uint8_t, kLightOne + 1>& srgbCodes() {
    static const auto codes = [] {
      std::array<std::uint8_t, kLightOne + 1> out{};
      for (std::size_t i = 0; i < out.size(); ++i) {
        out[i] = static_cast<std::uint8_t>(std::lround(lightToSrgb(static_cast<double>(i) / kLightOne) * 255.0));
      }
      return out;
    }();
    return codes;
  }
} // namespace

std::vector<std::uint8_t> embeddedProfile(const std::uint8_t* data, std::size_t size) {
  const Bytes d(data, data != nullptr ? size : 0);
  if (d.size() >= 4 && d[0] == 0xff && d[1] == 0xd8) {
    return jpegProfile(d);
  }
  if (named(d, 0, "\x89PNG\r\n\x1a\n")) {
    return pngProfile(d);
  }
  if (named(d, 0, "RIFF") && named(d, 8, "WEBP")) {
    return webpProfile(d);
  }
  return {};
}

std::optional<ColorProfile> ColorProfile::parse(Bytes icc) {
  if (icc.size() < 132 || icc.size() > kMaxProfile || !named(icc, 16, "RGB ") || !named(icc, 20, "XYZ ")) {
    return std::nullopt;
  }
  const auto tag = [&](std::string_view name) -> Bytes {
    const std::size_t count = std::min<std::size_t>(be32(icc, 128), 256);
    for (std::size_t i = 0; i < count; ++i) {
      const std::size_t at = 132 + i * 12;
      if (named(icc, at, name)) {
        const std::size_t start = be32(icc, at + 4);
        const std::size_t length = be32(icc, at + 8);
        return start <= icc.size() && length <= icc.size() - start ? icc.subspan(start, length) : Bytes{};
      }
    }
    return {};
  };
  ColorProfile out;
  std::array<std::array<double, 3>, 3> xyz{}; // by channel
  constexpr std::array<std::string_view, 3> kPrimaries{"rXYZ", "gXYZ", "bXYZ"};
  constexpr std::array<std::string_view, 3> kCurves{"rTRC", "gTRC", "bTRC"};
  for (std::size_t c = 0; c < 3; ++c) {
    const Bytes primary = tag(kPrimaries[c]);
    if (!named(primary, 0, "XYZ ") || primary.size() < 20 || !readCurve(tag(kCurves[c]), out.m_linear[c])) {
      return std::nullopt;
    }
    for (std::size_t i = 0; i < 3; ++i) {
      xyz[c][i] = fixed(primary, 8 + i * 4);
    }
  }
  bool same = true;
  for (std::size_t row = 0; row < 3; ++row) {
    for (std::size_t c = 0; c < 3; ++c) {
      double v = 0.0;
      for (std::size_t i = 0; i < 3; ++i) {
        v += kFromXyz[row][i] * xyz[c][i];
      }
      if (std::abs(v) > 8.0) { // no real screen or camera
        return std::nullopt;
      }
      same = same && std::abs(v - (row == c ? 1.0 : 0.0)) < 0.01;
      out.m_matrix[row][c] = static_cast<std::int32_t>(std::lround(v * (1 << kMatrixBits)));
    }
  }
  for (std::size_t c = 0; same && c < 3; ++c) {
    for (std::size_t i = 0; same && i < 256; ++i) {
      same = std::abs(static_cast<double>(out.m_linear[c][i]) / kLightOne - srgbToLight(static_cast<double>(i) / 255.0)) < 0.004;
    }
  }
  return same ? std::nullopt : std::optional(out);
}

void ColorProfile::toSrgb(std::span<std::uint8_t> pixels, std::size_t channels) const {
  if (channels != 3 && channels != 4) {
    return;
  }
  const auto& codes = srgbCodes();
  for (std::size_t at = 0; at + channels <= pixels.size(); at += channels) {
    std::uint8_t* p = pixels.data() + at;
    const std::int64_t r = m_linear[0][p[0]];
    const std::int64_t g = m_linear[1][p[1]];
    const std::int64_t b = m_linear[2][p[2]];
    for (std::size_t row = 0; row < 3; ++row) {
      const std::int64_t v =
          (m_matrix[row][0] * r + m_matrix[row][1] * g + m_matrix[row][2] * b + (1 << (kMatrixBits - 1))) >> kMatrixBits;
      p[row] = codes[static_cast<std::size_t>(std::clamp<std::int64_t>(v, 0, kLightOne))];
    }
  }
}

void convertToSrgb(const std::uint8_t* file, std::size_t size, std::span<std::uint8_t> pixels, std::size_t channels) {
  const auto icc = embeddedProfile(file, size);
  if (const auto profile = icc.empty() ? std::nullopt : ColorProfile::parse(icc)) {
    profile->toSrgb(pixels, channels);
  }
}
