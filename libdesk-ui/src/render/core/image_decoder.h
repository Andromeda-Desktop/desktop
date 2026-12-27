#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <vector>

// The largest image any decoder here allocates: 100 Mpx (400 MB RGBA). A small crafted file can claim far more.
inline constexpr std::uint64_t kMaxDecodePixels = 100'000'000;

struct DecodedRasterImage {
  std::vector<std::uint8_t> pixels;
  int width = 0;
  int height = 0;
};

// Any format, upright and in sRGB: ready to show. (JPEG XL keeps the colours its file names.)
[[nodiscard]] std::expected<DecodedRasterImage, std::string>
decodeRasterImage(const std::uint8_t* data, std::size_t size);

// Memory-safe formats only (wuffs: PNG, JPEG, GIF, BMP), EXIF orientation applied; for untrusted files decoded in
// process. This one and the next two leave the pixels in the file's own colours: convertToSrgb (color_profile.h) before
// they are shown.
[[nodiscard]] std::expected<DecodedRasterImage, std::string>
decodeWuffsImage(const std::uint8_t* data, std::size_t size);

// PNG only (wuffs), no EXIF orientation; links only the PNG codec, unlike decodeWuffsImage.
[[nodiscard]] std::expected<DecodedRasterImage, std::string>
decodePngImage(const std::uint8_t* data, std::size_t size);

// WebP only (libwebp), EXIF orientation applied; any other format is an error.
[[nodiscard]] std::expected<DecodedRasterImage, std::string>
decodeWebPImage(const std::uint8_t* data, std::size_t size);

struct DecodedRasterFrame {
  std::vector<std::uint8_t> rgba; // canvas-size, RGBA8 non-premul
  std::uint32_t durationMs = 0;
};

struct DecodedRasterAnimation {
  int width = 0;
  int height = 0;
  std::vector<DecodedRasterFrame> frames;
  bool truncated = false; // hit cap; later frames omitted
};

// Decode an animated GIF into RGBA frames with composited disposal/blend.
// `maxFrames` and `maxRgbaBytes` cap the resident decoded size; on overrun the
// returned `truncated` flag is set and the partial frames are returned (caller
// may fall back to first-frame-only display).
[[nodiscard]] std::expected<DecodedRasterAnimation, std::string>
decodeAnimatedGif(const std::uint8_t* data, std::size_t size, int maxFrames, std::size_t maxRgbaBytes);
