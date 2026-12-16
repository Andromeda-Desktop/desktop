#include "util/qr_image.h"

#include "core/lazy_library.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <qrencode.h>

// clang-format off
#define QRENCODE_FUNCTIONS(X) \
  X(QRcode_encodeString) X(QRcode_free)
// clang-format on
LAZY_LIBRARY(QrencodeApi, qrencode, LAZY_SONAME_QRENCODE, QRENCODE_FUNCTIONS)

namespace qr_image {

  namespace {

    constexpr std::uint8_t kInk[3] = {
        static_cast<std::uint8_t>(kInkRgb >> 16U), static_cast<std::uint8_t>((kInkRgb >> 8U) & 0xFFU),
        static_cast<std::uint8_t>(kInkRgb & 0xFFU)};

  } // namespace

  std::optional<Image> render(const std::string& text, float drawnSize) {
    const std::unique_ptr<QRcode, decltype(&QRcode_free)> qr(
        qrencode().QRcode_encodeString(text.c_str(), 0, QR_ECLEVEL_M, QR_MODE_8, 1), qrencode().QRcode_free
    );
    if (qr == nullptr) {
      return std::nullopt;
    }
    const int texels = std::max(1, static_cast<int>(std::ceil(2.0F * drawnSize / static_cast<float>(qr->width))));
    Image image;
    image.side = qr->width * texels;
    image.rgba.assign(static_cast<std::size_t>(image.side) * image.side * 4, 0xFF);
    for (int y = 0; y < image.side; ++y) {
      for (int x = 0; x < image.side; ++x) {
        if ((qr->data[((y / texels) * qr->width) + (x / texels)] & 1) != 0) {
          std::memcpy(&image.rgba[(static_cast<std::size_t>(y) * image.side + x) * 4], kInk, 3);
        }
      }
    }
    return image;
  }

} // namespace qr_image
