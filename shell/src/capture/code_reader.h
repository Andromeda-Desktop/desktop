#pragma once

#include "compositors/screencopy_capture.h"

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

// Reads QR codes and bar codes in a picture, offline. readCodes() blocks: call it on a worker thread. The first call
// also loads the library.
namespace capture {

  enum class CodeKind : std::uint8_t {
    Qr,
    MicroQr,
    Aztec,
    DataMatrix,
    Pdf417,
    Ean13,
    Ean8,
    UpcA,
    UpcE,
    Code128,
    Code93,
    Code39,
    Itf,
  };

  // Picture pixels, from the top left of the upright picture.
  struct PicturePoint {
    int x = 0;
    int y = 0;
    bool operator==(const PicturePoint&) const = default;
  };
  struct PictureArea {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
  };

  struct ReadCode {
    CodeKind kind = CodeKind::Qr;
    std::string text; // UTF-8, never empty
    // The code's own top left, top right, bottom right and bottom left: a tilted code has tilted corners.
    std::array<PicturePoint, 4> corners;
  };

  enum class CodeReadError : std::uint8_t {
    // The size does not fit the bytes, or the area is outside.
    BadPicture,
    Cancelled,
    // The module with the ZXing library is not installed or does not load.
    Unavailable,
  };

  // The codes in `area` of the picture (all of it without one), top to bottom. ZXing before 3.0 (Ubuntu 26.04) finds an
  // Aztec or Data Matrix code only near the middle of the area. A request to stop is seen between two
  // parts of the picture, within a fraction of a second.
  [[nodiscard]] std::expected<std::vector<ReadCode>, CodeReadError>
  readCodes(const ScreencopyImage& picture, std::optional<PictureArea> area = std::nullopt, std::stop_token stop = {});

  struct WebAddress {
    // Exactly what opens. Show all of it before the press that opens it.
    std::string full;
    // The part that says whose site it is.
    std::string host;
  };
  // The address in a code's text; nothing unless the whole text is one http or https address that reads as what it is:
  // no hidden, foreign or space characters, and no name before an @ that poses as the site.
  [[nodiscard]] std::optional<WebAddress> webAddress(std::string_view text);

} // namespace capture
