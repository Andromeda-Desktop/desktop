#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

// Photos in a colour range of their own (Display P3 from phones, Adobe RGB from cameras) carry an ICC profile, and
// without it their colours show duller than they are. Everything here draws sRGB, so their pixels are turned into it.
// RGB profiles of three primaries and three curves are read, which is what cameras, phones and screens write; every
// other kind (CMYK, table profiles) leaves the pixels as they are. Reads are bounds-checked: the file is untrusted.

// The ICC profile inside a JPEG, PNG or WebP file; empty when it has none.
[[nodiscard]] std::vector<std::uint8_t> embeddedProfile(const std::uint8_t* data, std::size_t size);

class ColorProfile {
public:
  // None for a profile that cannot be read or that is sRGB already: there is nothing to do.
  [[nodiscard]] static std::optional<ColorProfile> parse(std::span<const std::uint8_t> icc);
  // Turns 8-bit pixels of 3 or 4 channels into sRGB; a fourth channel is alpha (straight) and stays. Colours outside
  // sRGB go to its edge.
  void toSrgb(std::span<std::uint8_t> pixels, std::size_t channels) const;

private:
  std::array<std::array<std::int32_t, 256>, 3> m_linear{}; // light per code of each channel
  std::array<std::array<std::int32_t, 3>, 3> m_matrix{};   // to linear sRGB
};

// Both steps for one file: does nothing without a profile.
void convertToSrgb(const std::uint8_t* file, std::size_t size, std::span<std::uint8_t> pixels, std::size_t channels);
