#pragma once

#include <cstdint>
#include <optional>
#include <string>

// The color of a pixel as text, the same on an SDR and an HDR screen.
namespace capture {

  // How a screen's pixels are encoded: wp_color_manager_v1 values, as StillScreen carries them.
  struct PixelEncoding {
    std::uint32_t primaries = 0;
    std::uint32_t transferFunction = 0;
    // Nits of SDR white on an HDR screen, else 0.
    std::uint32_t sdrWhite = 0;
  };

  // Red, green and blue as the screen's buffer holds them, 0 to 1.
  struct EncodedPixel {
    float r = 0.0F;
    float g = 0.0F;
    float b = 0.0F;
  };
  // A pixel of a 32-bit buffer; nothing for a DRM format that no screen uses.
  [[nodiscard]] std::optional<EncodedPixel> unpackPixel(std::uint32_t pixel, std::uint32_t drmFormat);

  // sRGB, as an app or a web page writes it.
  struct ReadColor {
    std::uint8_t r = 0;
    std::uint8_t g = 0;
    std::uint8_t b = 0;
    // False: the pixel is brighter or more saturated than sRGB can say, and this is the nearest color.
    bool exact = true;
    bool operator==(const ReadColor&) const = default;
  };
  // Nothing for an encoding that the compositor does not use.
  [[nodiscard]] std::optional<ReadColor> readColor(const EncodedPixel& pixel, const PixelEncoding& encoding);

  [[nodiscard]] std::string hexText(const ReadColor& color); // #3366cc
  [[nodiscard]] std::string rgbText(const ReadColor& color); // rgb(51, 102, 204)
  [[nodiscard]] std::string hslText(const ReadColor& color); // hsl(220, 60%, 50%)

} // namespace capture
