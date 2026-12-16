#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace qr_image {

  // The card a code sits on and the text on it: fixed ink on paper in every theme, so a camera reads the code.
  inline constexpr std::uint32_t kPaperRgb = 0xFFFFFF;
  inline constexpr std::uint32_t kInkRgb = 0x141418;
  inline constexpr std::uint32_t kInkSecondaryRgb = 0x55555C;

  // A square RGBA image, `side` pixels wide: dark modules on opaque white.
  struct Image {
    int side = 0;
    std::vector<std::uint8_t> rgba;
  };

  // The QR code of `text` (error correction M, byte mode) with whole texels per module, enough of them that the
  // image is at least twice `drawnSize` pixels wide, so scaling it down keeps the module edges sharp. Loads
  // libqrencode on first use; nullopt when the text does not fit a code.
  [[nodiscard]] std::optional<Image> render(const std::string& text, float drawnSize);

} // namespace qr_image
