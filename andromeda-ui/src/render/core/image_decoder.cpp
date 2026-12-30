#include "render/core/image_decoder.h"

#include "render/core/codec_libraries.h"
#include "render/core/color_profile.h"
#include "render/core/heif_library.h"
#include "render/core/image_orientation.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <expected>
#include <jxl/types.h>
#include <memory>
#include <sys/mman.h>
#include <unistd.h>
#include <utility>
#include <vector>

#if defined(__x86_64__)
#include <cpuid.h>

namespace {
  struct CpuidLeaf {
    explicit CpuidLeaf(unsigned int leaf) : known(__get_cpuid_count(leaf, 0, &eax, &ebx, &ecx, &edx)) {}

    int read(unsigned int* a, unsigned int* b, unsigned int* c, unsigned int* d) const {
      *a = eax;
      *b = ebx;
      *c = ecx;
      *d = edx;
      return known;
    }

    unsigned int eax = 0;
    unsigned int ebx = 0;
    unsigned int ecx = 0;
    unsigned int edx = 0;
    int known = 0;
  };
  const CpuidLeaf kCpuidLeaf1(1);
  const CpuidLeaf kCpuidLeaf7(7);
} // namespace

// Wuffs asks for leaves 1 and 7 again for every JPEG block, and the instruction is slow: more than half of a decode.
#define __get_cpuid(leaf, a, b, c, d) (kCpuidLeaf##leaf.read(a, b, c, d))
#define __get_cpuid_count(leaf, subleaf, a, b, c, d) (kCpuidLeaf##leaf.read(a, b, c, d))
#endif

#define WUFFS_IMPLEMENTATION
#include "wuffs-v0.4.c"

namespace {

  class RgbaDecodeCallbacks final : public wuffs_aux::DecodeImageCallbacks {
  public:
    explicit RgbaDecodeCallbacks(const DecodeOptions& options) : m_options(options) {}

    wuffs_base__pixel_format SelectPixfmt(const wuffs_base__image_config& imageConfig) override {
      (void)imageConfig;
      return wuffs_base__make_pixel_format(WUFFS_BASE__PIXEL_FORMAT__RGBA_NONPREMUL);
    }

    AllocPixbufResult AllocPixbuf(const wuffs_base__image_config& imageConfig, bool allowUninitializedMemory) override {
      const auto& pix = imageConfig.pixcfg;
      if (static_cast<std::uint64_t>(pix.width()) * pix.height() > kMaxDecodePixels) {
        return AllocPixbufResult("image too large");
      }
      (void)allowUninitializedMemory;
      if (m_options.beforePixels) {
        m_options.beforePixels(static_cast<std::uint64_t>(pix.width()) * pix.height());
      }
      // Wuffs decodes straight into the returned vector, so a decode holds one copy of the pixels, not two.
      pixels.resize(pix.pixbuf_len());
      wuffs_base__pixel_buffer pixbuf;
      const wuffs_base__status status =
          pixbuf.set_from_slice(&pix, wuffs_base__make_slice_u8(pixels.data(), pixels.size()));
      if (!status.is_ok()) {
        return AllocPixbufResult(status.message());
      }
      return AllocPixbufResult(wuffs_aux::MemOwner(nullptr, &free), pixbuf);
    }

    std::vector<std::uint8_t> pixels;

  private:
    const DecodeOptions& m_options;
  };

  // Returns true if the buffer starts with the RIFF....WEBP signature.
  bool isWebP(const std::uint8_t* data, std::size_t size) {
    return size >= 12
        && data[0] == 'R'
        && data[1] == 'I'
        && data[2] == 'F'
        && data[3] == 'F'
        && data[8] == 'W'
        && data[9] == 'E'
        && data[10] == 'B'
        && data[11] == 'P';
  }

  bool isIco(const std::uint8_t* data, std::size_t size) {
    return size >= 6 && data[0] == 0x00 && data[1] == 0x00 && data[2] == 0x01 && data[3] == 0x00;
  }

  bool isPng(const std::uint8_t* data, std::size_t size) {
    return size >= 8
        && data[0] == 0x89
        && data[1] == 'P'
        && data[2] == 'N'
        && data[3] == 'G'
        && data[4] == 0x0D
        && data[5] == 0x0A
        && data[6] == 0x1A
        && data[7] == 0x0A;
  }

  std::uint16_t readU16LE(const std::uint8_t* p) { return static_cast<std::uint16_t>(p[0] | (p[1] << 8)); }

  std::uint32_t readU32LE(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0])
        | (static_cast<std::uint32_t>(p[1]) << 8)
        | (static_cast<std::uint32_t>(p[2]) << 16)
        | (static_cast<std::uint32_t>(p[3]) << 24);
  }

  // ICO files contain a directory of sub-images (PNG or BMP DIB). Pick the
  // largest one and decode it through the normal raster pipeline. For BMP
  // sub-images we prepend a synthetic BITMAPFILEHEADER so wuffs sees a
  // complete BMP.
  std::expected<DecodedRasterImage, std::string> decodeIco(const std::uint8_t* data, std::size_t size) {
    const std::uint16_t count = readU16LE(data + 4);
    if (count == 0) {
      return std::unexpected("ICO file has no images");
    }

    const std::size_t dirEnd = 6 + static_cast<std::size_t>(count) * 16;
    if (dirEnd > size) {
      return std::unexpected("ICO directory extends past end of file");
    }

    int bestIdx = -1;
    int bestArea = 0;
    int bestBpp = 0;
    for (int i = 0; i < count; ++i) {
      const std::uint8_t* entry = data + 6 + i * 16;
      int w = entry[0] == 0 ? 256 : entry[0];
      int h = entry[1] == 0 ? 256 : entry[1];
      int bpp = readU16LE(entry + 6);
      int area = w * h;
      if (area > bestArea || (area == bestArea && bpp > bestBpp)) {
        bestArea = area;
        bestBpp = bpp;
        bestIdx = i;
      }
    }

    const std::uint8_t* entry = data + 6 + bestIdx * 16;
    const std::uint32_t imgSize = readU32LE(entry + 8);
    const std::uint32_t imgOffset = readU32LE(entry + 12);

    if (static_cast<std::size_t>(imgOffset) + imgSize > size || imgSize == 0) {
      return std::unexpected("ICO entry points outside file");
    }

    const std::uint8_t* imgData = data + imgOffset;

    if (isPng(imgData, imgSize)) {
      return decodeRasterImage(imgData, imgSize);
    }

    // BMP DIB sub-image. Standard BMP decoders (wuffs) treat 32bpp as BGRX
    // (alpha forced to 0xFF), but ICO uses that byte as real alpha. Decode
    // 32bpp manually; for other depths fall back to wuffs + AND mask.
    if (imgSize < 40) {
      return std::unexpected("ICO BMP sub-image too small for BITMAPINFOHEADER");
    }

    const std::uint32_t dibHeaderSize = readU32LE(imgData);
    const auto dibWidth = static_cast<std::int32_t>(readU32LE(imgData + 4));
    const auto dibHeight = static_cast<std::int32_t>(readU32LE(imgData + 8));
    const std::uint16_t bpp = readU16LE(imgData + 14);
    const int width = dibWidth > 0 ? dibWidth : -dibWidth;
    const int height = (dibHeight > 0 ? dibHeight : -dibHeight) / 2;

    if (width <= 0 || height <= 0 || width > 1024 || height > 1024) {
      return std::unexpected("ICO BMP sub-image has invalid dimensions");
    }

    const std::size_t rowStride = static_cast<std::size_t>(((width * bpp + 31) / 32)) * 4;
    const std::size_t pixelDataSize = rowStride * static_cast<std::size_t>(height);
    const std::size_t pixelDataOffset = dibHeaderSize;

    if (pixelDataOffset + pixelDataSize > imgSize) {
      return std::unexpected("ICO BMP pixel data extends past sub-image");
    }

    if (bpp == 32) {
      DecodedRasterImage decoded;
      decoded.width = width;
      decoded.height = height;
      decoded.pixels.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4);

      const std::uint8_t* pixels = imgData + pixelDataOffset;
      const bool bottomUp = dibHeight > 0;
      for (int y = 0; y < height; ++y) {
        const int srcRow = bottomUp ? (height - 1 - y) : y;
        const std::uint8_t* srcLine = pixels + static_cast<std::size_t>(srcRow) * rowStride;
        std::uint8_t* dstLine =
            decoded.pixels.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(width) * 4;
        for (int x = 0; x < width; ++x) {
          dstLine[x * 4 + 0] = srcLine[x * 4 + 2]; // R
          dstLine[x * 4 + 1] = srcLine[x * 4 + 1]; // G
          dstLine[x * 4 + 2] = srcLine[x * 4 + 0]; // B
          dstLine[x * 4 + 3] = srcLine[x * 4 + 3]; // A
        }
      }
      return decoded;
    }

    // Non-32bpp: delegate to wuffs, then apply the AND mask for transparency.
    constexpr std::size_t kBmpHeaderSize = 14;
    std::vector<std::uint8_t> bmp(kBmpHeaderSize + imgSize);
    std::memcpy(bmp.data() + kBmpHeaderSize, imgData, imgSize);

    // Fix double-height → real height in the DIB header.
    {
      const std::int32_t realHeight = dibHeight > 0 ? dibHeight / 2 : dibHeight;
      const auto rh = static_cast<std::uint32_t>(realHeight);
      bmp[kBmpHeaderSize + 8] = static_cast<std::uint8_t>(rh & 0xFF);
      bmp[kBmpHeaderSize + 9] = static_cast<std::uint8_t>((rh >> 8) & 0xFF);
      bmp[kBmpHeaderSize + 10] = static_cast<std::uint8_t>((rh >> 16) & 0xFF);
      bmp[kBmpHeaderSize + 11] = static_cast<std::uint8_t>((rh >> 24) & 0xFF);
    }

    const auto pixelOffset = static_cast<std::uint32_t>(kBmpHeaderSize + dibHeaderSize);
    const auto totalSize = static_cast<std::uint32_t>(bmp.size());

    bmp[0] = 'B';
    bmp[1] = 'M';
    bmp[2] = static_cast<std::uint8_t>(totalSize & 0xFF);
    bmp[3] = static_cast<std::uint8_t>((totalSize >> 8) & 0xFF);
    bmp[4] = static_cast<std::uint8_t>((totalSize >> 16) & 0xFF);
    bmp[5] = static_cast<std::uint8_t>((totalSize >> 24) & 0xFF);
    bmp[6] = 0;
    bmp[7] = 0;
    bmp[8] = 0;
    bmp[9] = 0;
    bmp[10] = static_cast<std::uint8_t>(pixelOffset & 0xFF);
    bmp[11] = static_cast<std::uint8_t>((pixelOffset >> 8) & 0xFF);
    bmp[12] = static_cast<std::uint8_t>((pixelOffset >> 16) & 0xFF);
    bmp[13] = static_cast<std::uint8_t>((pixelOffset >> 24) & 0xFF);

    auto decoded = decodeRasterImage(bmp.data(), bmp.size());
    if (!decoded)
      return decoded;

    // Apply the 1bpp AND mask that follows the pixel data.
    const std::size_t andRowStride = static_cast<std::size_t>(((width + 31) / 32)) * 4;
    const std::size_t andOffset = pixelDataOffset + pixelDataSize;
    if (andOffset + andRowStride * static_cast<std::size_t>(height) <= imgSize) {
      const std::uint8_t* andMask = imgData + andOffset;
      const bool bottomUp = dibHeight > 0;
      for (int y = 0; y < height; ++y) {
        const int maskRow = bottomUp ? (height - 1 - y) : y;
        const std::uint8_t* maskLine = andMask + static_cast<std::size_t>(maskRow) * andRowStride;
        std::uint8_t* dstLine =
            decoded->pixels.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(width) * 4;
        for (int x = 0; x < width; ++x) {
          if (maskLine[x / 8] & (0x80 >> (x % 8)))
            dstLine[x * 4 + 3] = 0;
        }
      }
    }

    return decoded;
  }

  // libwebp's still decoder rejects an animated bitstream outright, so animated cover art is
  // shown as its first frame.
  std::expected<DecodedRasterImage, std::string> decodeWebPFirstFrame(const std::uint8_t* data, std::size_t size) {
    WebPAnimDecoderOptions options;
    if (!webpDemux().WebPAnimDecoderOptionsInitInternal(&options, WEBP_DEMUX_ABI_VERSION)) {
      return std::unexpected("libwebp: failed to init animation decoder");
    }
    options.color_mode = MODE_RGBA;

    const WebPData webpData{.bytes = data, .size = size};
    WebPAnimDecoder* decoder = webpDemux().WebPAnimDecoderNewInternal(&webpData, &options, WEBP_DEMUX_ABI_VERSION);
    if (decoder == nullptr) {
      return std::unexpected("libwebp: failed to open WebP animation");
    }

    WebPAnimInfo info;
    std::uint8_t* frame = nullptr;
    int timestamp = 0;
    if (!webpDemux().WebPAnimDecoderGetInfo(decoder, &info)
        || !webpDemux().WebPAnimDecoderGetNext(decoder, &frame, &timestamp)) {
      webpDemux().WebPAnimDecoderDelete(decoder);
      return std::unexpected("libwebp: failed to decode first WebP animation frame");
    }

    // The frame buffer belongs to the decoder and holds one tightly packed RGBA canvas.
    DecodedRasterImage decoded;
    decoded.width = static_cast<int>(info.canvas_width);
    decoded.height = static_cast<int>(info.canvas_height);
    const std::size_t bytes = static_cast<std::size_t>(info.canvas_width) * info.canvas_height * 4;
    decoded.pixels.assign(frame, frame + bytes);
    webpDemux().WebPAnimDecoderDelete(decoder);
    return decoded;
  }

  std::expected<DecodedRasterImage, std::string>
  decodeWebP(const std::uint8_t* data, std::size_t size, const DecodeOptions& options = {}) {
    WebPBitstreamFeatures features;
    if (webp().WebPGetFeaturesInternal(data, size, &features, WEBP_DECODER_ABI_VERSION) != VP8_STATUS_OK) {
      return std::unexpected("libwebp: failed to read WebP header");
    }
    if (static_cast<std::uint64_t>(features.width) * static_cast<std::uint64_t>(features.height) > kMaxDecodePixels) {
      return std::unexpected("libwebp: image too large");
    }
    if (options.beforePixels) {
      options.beforePixels(static_cast<std::uint64_t>(features.width) * static_cast<std::uint64_t>(features.height));
    }
    if (features.has_animation) {
      return decodeWebPFirstFrame(data, size);
    }

    DecodedRasterImage decoded;
    decoded.width = features.width;
    decoded.height = features.height;
    decoded.pixels.resize(static_cast<std::size_t>(features.width) * static_cast<std::size_t>(features.height) * 4);
    if (webp().WebPDecodeRGBAInto(data, size, decoded.pixels.data(), decoded.pixels.size(), features.width * 4) == nullptr) {
      return std::unexpected("libwebp: failed to decode WebP image");
    }
    return decoded;
  }

  // The two JPEG XL signatures: a bare codestream and the ISO BMFF container box.
  bool isJxl(const std::uint8_t* data, std::size_t size) {
    static constexpr std::uint8_t kCodestream[] = {0xFF, 0x0A};
    static constexpr std::uint8_t kContainer[] = {0, 0, 0, 0x0C, 'J', 'X', 'L', ' ', 0x0D, 0x0A, 0x87, 0x0A};
    return (size >= sizeof(kCodestream) && std::memcmp(data, kCodestream, sizeof(kCodestream)) == 0)
        || (size >= sizeof(kContainer) && std::memcmp(data, kContainer, sizeof(kContainer)) == 0);
  }

  // Decoder and runner are call-local: worker threads (thumbnails, async textures)
  // decode concurrently, and libjxl forbids sharing either across threads.
  std::expected<DecodedRasterImage, std::string> decodeJxl(const std::uint8_t* data, std::size_t size) {
    auto runner = codec_libraries::JxlRunnerHandle(jxlThreads().JxlResizableParallelRunnerCreate(nullptr));
    auto decoder = codec_libraries::JxlDecoderHandle(jxl().JxlDecoderCreate(nullptr));
    if (runner == nullptr || decoder == nullptr) {
      return std::unexpected("libjxl: failed to create decoder");
    }

    if (jxl().JxlDecoderSubscribeEvents(decoder.get(), JXL_DEC_BASIC_INFO | JXL_DEC_FULL_IMAGE) != JXL_DEC_SUCCESS
        || jxl().JxlDecoderSetParallelRunner(decoder.get(), jxlThreads().JxlResizableParallelRunner, runner.get())
            != JXL_DEC_SUCCESS
        // Codestreams flagged alpha_premultiplied decode premultiplied; the pipeline wants straight alpha.
        // No-op for straight-alpha and alpha-less images.
        || jxl().JxlDecoderSetUnpremultiplyAlpha(decoder.get(), JXL_TRUE) != JXL_DEC_SUCCESS
        || jxl().JxlDecoderSetInput(decoder.get(), data, size) != JXL_DEC_SUCCESS) {
      return std::unexpected("libjxl: failed to configure decoder");
    }
    jxl().JxlDecoderCloseInput(decoder.get());

    constexpr JxlPixelFormat kFormat{4, JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0};
    DecodedRasterImage decoded;
    for (;;) {
      switch (jxl().JxlDecoderProcessInput(decoder.get())) {
      case JXL_DEC_BASIC_INFO: {
        JxlBasicInfo info;
        if (jxl().JxlDecoderGetBasicInfo(decoder.get(), &info) != JXL_DEC_SUCCESS) {
          return std::unexpected("libjxl: failed to read image header");
        }
        if (static_cast<std::uint64_t>(info.xsize) * info.ysize > kMaxDecodePixels) {
          return std::unexpected("libjxl: image too large");
        }
        // Orientation is already applied; xsize/ysize are the display dimensions.
        decoded.width = static_cast<int>(info.xsize);
        decoded.height = static_cast<int>(info.ysize);
        jxlThreads().JxlResizableParallelRunnerSetThreads(
            runner.get(), jxlThreads().JxlResizableParallelRunnerSuggestThreads(info.xsize, info.ysize)
        );
        break;
      }
      case JXL_DEC_NEED_IMAGE_OUT_BUFFER: {
        std::size_t needed = 0;
        if (jxl().JxlDecoderImageOutBufferSize(decoder.get(), &kFormat, &needed) != JXL_DEC_SUCCESS) {
          return std::unexpected("libjxl: failed to size output buffer");
        }
        decoded.pixels.resize(needed);
        if (jxl().JxlDecoderSetImageOutBuffer(decoder.get(), &kFormat, decoded.pixels.data(), decoded.pixels.size())
            != JXL_DEC_SUCCESS) {
          return std::unexpected("libjxl: failed to bind output buffer");
        }
        break;
      }
      case JXL_DEC_FULL_IMAGE:
        // Animation: later frames overwrite the buffer, last displayed frame wins.
        break;
      case JXL_DEC_SUCCESS:
        if (decoded.width <= 0 || decoded.height <= 0 || decoded.pixels.empty()) {
          return std::unexpected("libjxl: decoded image has no pixel data");
        }
        return decoded;
      default:
        return std::unexpected("libjxl: failed to decode JPEG XL image");
      }
    }
  }

  std::expected<DecodedRasterImage, std::string>
  decodeWuffs(const std::uint8_t* data, std::size_t size, const DecodeOptions& options = {}) {
    auto input = wuffs_aux::sync_io::MemoryInput(data, size);
    auto callbacks = RgbaDecodeCallbacks(options);
    auto result = wuffs_aux::DecodeImage(callbacks, input);
    if (!result.error_message.empty()) {
      return std::unexpected(result.error_message);
    }

    auto plane = result.pixbuf.plane(0);
    if ((plane.ptr == nullptr) || (plane.width == 0) || (plane.height == 0)) {
      return std::unexpected("decoded image has no pixel data");
    }

    DecodedRasterImage decoded;
    decoded.width = static_cast<int>(result.pixbuf.pixcfg.width());
    decoded.height = static_cast<int>(result.pixbuf.pixcfg.height());
    decoded.pixels = std::move(callbacks.pixels);
    return decoded;
  }

} // namespace

std::expected<DecodedRasterImage, std::string> decodeRasterImage(const std::uint8_t* data, std::size_t size) {
  if ((data == nullptr) || (size == 0)) {
    return std::unexpected("empty image buffer");
  }

  // libjxl and libheif resolve the container orientation themselves; the other decoders never
  // see the container's EXIF block, so it is applied to their pixels here.
  if (isJxl(data, size)) {
    return decodeJxl(data, size);
  }
  if (isHeifContainer(data, size)) {
    return decodeHeif(data, size);
  }

  auto decoded = isWebP(data, size) ? decodeWebP(data, size)
      : isIco(data, size)           ? decodeIco(data, size)
                                    : decodeWuffs(data, size);
  if (!decoded) {
    return decoded;
  }

  convertToSrgb(data, size, decoded->pixels, 4);
  applyImageOrientation(decoded->pixels, decoded->width, decoded->height, exifOrientation(data, size));
  return decoded;
}

std::expected<DecodedRasterImage, std::string>
decodeWebPImage(const std::uint8_t* data, std::size_t size, const DecodeOptions& options) {
  if ((data == nullptr) || !isWebP(data, size)) {
    return std::unexpected("not a WebP image");
  }
  auto decoded = decodeWebP(data, size, options);
  if (decoded && options.applyOrientation) {
    applyImageOrientation(decoded->pixels, decoded->width, decoded->height, exifOrientation(data, size));
  }
  return decoded;
}

std::expected<DecodedRasterImage, std::string>
decodeWuffsImage(const std::uint8_t* data, std::size_t size, const DecodeOptions& options) {
  if ((data == nullptr) || (size == 0)) {
    return std::unexpected("empty image buffer");
  }
  auto decoded = decodeWuffs(data, size, options);
  if (decoded && options.applyOrientation) {
    applyImageOrientation(decoded->pixels, decoded->width, decoded->height, exifOrientation(data, size));
  }
  return decoded;
}

namespace {
  // Whether the first scan of a JPEG holds every component of its frame, so that one pass gives complete pixels.
  bool firstScanIsComplete(const std::uint8_t* data, std::size_t size) {
    int frameComponents = 0;
    std::size_t at = 2;
    while (at + 4 <= size && data[at] == 0xFF) {
      const std::uint8_t marker = data[at + 1];
      if (marker == 0xFF) { // a fill byte
        ++at;
        continue;
      }
      const std::size_t length = (static_cast<std::size_t>(data[at + 2]) << 8) | data[at + 3];
      const std::size_t body = at + 4;
      if (marker == 0xDA) {
        return frameComponents > 0 && body < size && data[body] == frameComponents;
      }
      const bool frame = marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC;
      if (frame && length >= 8 && body + 5 < size) {
        frameComponents = data[body + 5];
      }
      at += 2 + length;
    }
    return false;
  }
} // namespace

std::optional<DecodedRasterImage> decodeLargeJpegReduced(const std::uint8_t* data, std::size_t size, int longEdge) {
  constexpr std::uint64_t kLargePixels = 12'500'000;
  constexpr std::size_t kInputStep = 64U * 1024U;
  constexpr std::uint32_t kTallestBlockRow = 32;
  if (data == nullptr || size < 3 || data[0] != 0xFF || data[1] != 0xD8 || data[2] != 0xFF || longEdge <= 0) {
    return std::nullopt;
  }
  auto decoder = wuffs_jpeg__decoder::alloc();
  if (!decoder) {
    return std::nullopt;
  }
  // Without a work buffer this quality writes each block to the pixels at once; other kinds of JPEG are an error.
  (void)decoder->set_quirk(WUFFS_BASE__QUIRK_QUALITY, WUFFS_BASE__QUIRK_QUALITY__VALUE__LOWER_QUALITY);
  auto src = wuffs_base__ptr_u8__reader(const_cast<std::uint8_t*>(data), size, true);
  wuffs_base__image_config config{};
  if (!decoder->decode_image_config(&config, &src).is_ok()) {
    return std::nullopt;
  }
  const std::uint32_t width = config.pixcfg.width();
  const std::uint32_t height = config.pixcfg.height();
  const std::uint64_t pixels = static_cast<std::uint64_t>(width) * height;
  const std::uint32_t factor = std::max(width, height) / static_cast<std::uint32_t>(longEdge);
  if (pixels <= kLargePixels || pixels > kMaxDecodePixels || factor < 2 || !firstScanIsComplete(data, size)) {
    return std::nullopt;
  }
  config.pixcfg.set(WUFFS_BASE__PIXEL_FORMAT__BGRA_NONPREMUL, WUFFS_BASE__PIXEL_SUBSAMPLING__NONE, width, height);

  // Address space for the whole picture; only the rows between the decoder and the averaging take memory.
  const std::size_t rowBytes = static_cast<std::size_t>(width) * 4;
  const std::size_t fullBytes = rowBytes * height;
  void* const mapping =
      ::mmap(nullptr, fullBytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  if (mapping == MAP_FAILED) {
    return std::nullopt;
  }
  auto* const full = static_cast<std::uint8_t*>(mapping);
  const auto unmap = [fullBytes](void* at) { ::munmap(at, fullBytes); };
  const std::unique_ptr<void, decltype(unmap)> owner(mapping, unmap);
  wuffs_base__pixel_buffer pixbuf{};
  if (!pixbuf.set_from_slice(&config.pixcfg, wuffs_base__make_slice_u8(full, fullBytes)).is_ok()) {
    return std::nullopt;
  }

  DecodedRasterImage reduced;
  reduced.width = static_cast<int>((width + factor - 1) / factor);
  reduced.height = static_cast<int>((height + factor - 1) / factor);
  reduced.pixels.reserve(static_cast<std::size_t>(reduced.width) * static_cast<std::size_t>(reduced.height) * 4);
  std::vector<std::uint32_t> sums(static_cast<std::size_t>(reduced.width) * 3);
  std::uint32_t taken = 0;
  std::size_t released = 0;
  const auto averageRows = [&](std::uint32_t rows) {
    std::ranges::fill(sums, 0U);
    for (std::uint32_t y = taken; y < taken + rows; ++y) {
      const std::uint8_t* pixel = full + (y * rowBytes);
      for (std::uint32_t x = 0, cell = 0; x < width; ++cell) {
        for (const std::uint32_t end = std::min(x + factor, width); x < end; ++x, pixel += 4) {
          sums[(cell * 3) + 0] += pixel[2];
          sums[(cell * 3) + 1] += pixel[1];
          sums[(cell * 3) + 2] += pixel[0];
        }
      }
    }
    for (std::uint32_t cell = 0; cell * factor < width; ++cell) {
      const std::uint32_t count = rows * std::min(factor, width - (cell * factor));
      for (std::uint32_t channel = 0; channel < 3; ++channel) {
        reduced.pixels.push_back(static_cast<std::uint8_t>((sums[(cell * 3) + channel] + (count / 2)) / count));
      }
      reduced.pixels.push_back(255);
    }
    taken += rows;
  };

  const std::size_t inputEnd = src.meta.wi;
  std::size_t fed = src.meta.ri;
  while (true) {
    fed = std::min(inputEnd, fed + kInputStep);
    src.meta.wi = fed;
    src.meta.closed = fed == inputEnd;
    const auto status =
        decoder->decode_frame(&pixbuf, &src, WUFFS_BASE__PIXEL_BLEND__SRC, wuffs_base__empty_slice_u8(), nullptr);
    if (status.is_ok()) {
      while (taken < height) {
        averageRows(std::min(factor, height - taken));
      }
      return reduced;
    }
    if (status.repr != wuffs_base__suspension__short_read || src.meta.closed) {
      return std::nullopt;
    }
    // The alpha of an unwritten pixel is 0. Once a block row has begun, every row above it is complete.
    while (taken + factor + kTallestBlockRow < height
           && full[((taken + factor + kTallestBlockRow) * rowBytes) + 3] != 0) {
      averageRows(factor);
    }
    const std::size_t page = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
    if (const std::size_t done = taken * rowBytes / page * page; done > released) {
      (void)::madvise(full + released, done - released, MADV_DONTNEED);
      released = done;
    }
  }
}

std::expected<DecodedRasterImage, std::string> decodePngImage(const std::uint8_t* data, std::size_t size) {
  if ((data == nullptr) || !isPng(data, size)) {
    return std::unexpected("not a PNG image");
  }
  auto decoder = wuffs_png__decoder::alloc();
  if (!decoder) {
    return std::unexpected("out of memory");
  }
  auto src = wuffs_base__ptr_u8__reader(const_cast<std::uint8_t*>(data), size, true);
  wuffs_base__image_config config{};
  if (auto status = decoder->decode_image_config(&config, &src); !status.is_ok()) {
    return std::unexpected(status.message());
  }
  const std::uint32_t width = config.pixcfg.width();
  const std::uint32_t height = config.pixcfg.height();
  if (static_cast<std::uint64_t>(width) * height > kMaxDecodePixels) {
    return std::unexpected("image too large");
  }
  config.pixcfg.set(WUFFS_BASE__PIXEL_FORMAT__RGBA_NONPREMUL, WUFFS_BASE__PIXEL_SUBSAMPLING__NONE, width, height);

  DecodedRasterImage decoded;
  decoded.width = static_cast<int>(width);
  decoded.height = static_cast<int>(height);
  decoded.pixels.resize(static_cast<std::size_t>(width) * height * 4);
  wuffs_base__pixel_buffer pixbuf{};
  if (auto status = pixbuf.set_from_slice(
          &config.pixcfg, wuffs_base__make_slice_u8(decoded.pixels.data(), decoded.pixels.size())
      );
      !status.is_ok()) {
    return std::unexpected(status.message());
  }
  std::vector<std::uint8_t> work(decoder->workbuf_len().max_incl);
  if (auto status = decoder->decode_frame(
          &pixbuf, &src, WUFFS_BASE__PIXEL_BLEND__SRC, wuffs_base__make_slice_u8(work.data(), work.size()), nullptr
      );
      !status.is_ok()) {
    return std::unexpected(status.message());
  }
  return decoded;
}

namespace {

  bool isGif(const std::uint8_t* data, std::size_t size) {
    return size >= 6
        && data[0] == 'G'
        && data[1] == 'I'
        && data[2] == 'F'
        && data[3] == '8'
        && (data[4] == '7' || data[4] == '9')
        && data[5] == 'a';
  }

  // GIF disposal applied to the persistent canvas BEFORE drawing the next
  // frame, given the previous frame's disposal code and bounds.
  void applyDisposal(
      std::uint8_t* canvas, int canvasWidth, int canvasHeight, wuffs_base__animation_disposal disposal,
      wuffs_base__rect_ie_u32 bounds, const std::uint8_t* previous
  ) {
    if (disposal == WUFFS_BASE__ANIMATION_DISPOSAL__NONE) {
      return;
    }
    const std::uint32_t x0 = std::min<std::uint32_t>(bounds.min_incl_x, static_cast<std::uint32_t>(canvasWidth));
    const std::uint32_t y0 = std::min<std::uint32_t>(bounds.min_incl_y, static_cast<std::uint32_t>(canvasHeight));
    const std::uint32_t x1 = std::min<std::uint32_t>(bounds.max_excl_x, static_cast<std::uint32_t>(canvasWidth));
    const std::uint32_t y1 = std::min<std::uint32_t>(bounds.max_excl_y, static_cast<std::uint32_t>(canvasHeight));
    if (x1 <= x0 || y1 <= y0) {
      return;
    }
    const std::size_t stride = static_cast<std::size_t>(canvasWidth) * 4;
    const std::size_t rowBytes = static_cast<std::size_t>(x1 - x0) * 4;
    if (disposal == WUFFS_BASE__ANIMATION_DISPOSAL__RESTORE_BACKGROUND) {
      for (std::uint32_t y = y0; y < y1; ++y) {
        std::memset(canvas + y * stride + x0 * 4, 0, rowBytes);
      }
    } else if (disposal == WUFFS_BASE__ANIMATION_DISPOSAL__RESTORE_PREVIOUS && previous != nullptr) {
      for (std::uint32_t y = y0; y < y1; ++y) {
        std::memcpy(canvas + y * stride + x0 * 4, previous + y * stride + x0 * 4, rowBytes);
      }
    }
  }

  std::uint32_t clampGifDurationMs(wuffs_base__flicks duration) {
    constexpr std::int64_t kFlicksPerSecond = WUFFS_BASE__FLICKS_PER_SECOND;
    const std::int64_t ms = (static_cast<std::int64_t>(duration) * 1000) / kFlicksPerSecond;
    if (ms < 10) {
      return 100; // browsers' rule for "0 / ASAP" GIFs
    }
    return static_cast<std::uint32_t>(ms);
  }

} // namespace

std::expected<DecodedRasterAnimation, std::string>
decodeAnimatedGif(const std::uint8_t* data, std::size_t size, int maxFrames, std::size_t maxRgbaBytes) {
  auto fail = [](const char* msg) -> std::expected<DecodedRasterAnimation, std::string> {
    return std::unexpected(msg);
  };

  if (data == nullptr || size == 0) {
    return fail("empty image buffer");
  }
  if (!isGif(data, size)) {
    return fail("not a GIF");
  }

  auto dec = wuffs_gif__decoder::alloc_as__wuffs_base__image_decoder();
  if (!dec) {
    return fail("failed to allocate GIF decoder");
  }

  wuffs_base__io_buffer io = wuffs_base__ptr_u8__reader(const_cast<std::uint8_t*>(data), size, /*closed=*/true);

  wuffs_base__image_config imgcfg{};
  {
    wuffs_base__status st = dec->decode_image_config(&imgcfg, &io);
    if (st.repr != nullptr) {
      return fail(st.repr);
    }
  }

  const std::uint32_t width = wuffs_base__pixel_config__width(&imgcfg.pixcfg);
  const std::uint32_t height = wuffs_base__pixel_config__height(&imgcfg.pixcfg);
  if (width == 0 || height == 0) {
    return fail("GIF has zero dimensions");
  }
  const std::uint64_t canvasBytes64 = static_cast<std::uint64_t>(width) * height * 4;
  if (canvasBytes64 > maxRgbaBytes) {
    return fail("GIF canvas exceeds size cap");
  }
  const auto canvasBytes = static_cast<std::size_t>(canvasBytes64);

  wuffs_base__pixel_config pixcfg{};
  wuffs_base__pixel_config__set(
      &pixcfg, WUFFS_BASE__PIXEL_FORMAT__RGBA_NONPREMUL, WUFFS_BASE__PIXEL_SUBSAMPLING__NONE, width, height
  );

  std::vector<std::uint8_t> canvas(canvasBytes, 0);
  std::vector<std::uint8_t> previous; // lazy-allocated only if a RESTORE_PREVIOUS frame appears

  wuffs_base__pixel_buffer pb{};
  {
    wuffs_base__status st =
        wuffs_base__pixel_buffer__set_from_slice(&pb, &pixcfg, wuffs_base__make_slice_u8(canvas.data(), canvasBytes));
    if (st.repr != nullptr) {
      return fail(st.repr);
    }
  }

  const std::uint64_t workbufLen = dec->workbuf_len().max_incl;
  std::vector<std::uint8_t> workbuf(static_cast<std::size_t>(workbufLen));
  wuffs_base__slice_u8 workbufSlice = wuffs_base__make_slice_u8(workbuf.data(), workbuf.size());

  DecodedRasterAnimation result;
  result.width = static_cast<int>(width);
  result.height = static_cast<int>(height);

  wuffs_base__animation_disposal prevDisposal = WUFFS_BASE__ANIMATION_DISPOSAL__NONE;
  wuffs_base__rect_ie_u32 prevBounds = wuffs_base__empty_rect_ie_u32();
  std::size_t cumulativeBytes = 0;

  while (true) {
    wuffs_base__frame_config fc{};
    wuffs_base__status fcStatus = dec->decode_frame_config(&fc, &io);
    if (fcStatus.repr == wuffs_base__note__end_of_data) {
      break;
    }
    if (fcStatus.repr != nullptr) {
      if (result.frames.empty()) {
        return fail(fcStatus.repr);
      }
      // Tolerate trailing decode noise after we already have valid frames.
      break;
    }

    applyDisposal(
        canvas.data(), static_cast<int>(width), static_cast<int>(height), prevDisposal, prevBounds,
        previous.empty() ? nullptr : previous.data()
    );

    const wuffs_base__animation_disposal currentDisposal = fc.disposal();
    if (currentDisposal == WUFFS_BASE__ANIMATION_DISPOSAL__RESTORE_PREVIOUS) {
      if (previous.size() != canvasBytes) {
        previous.assign(canvasBytes, 0);
      }
      std::memcpy(previous.data(), canvas.data(), canvasBytes);
    }

    const wuffs_base__pixel_blend blend =
        fc.overwrite_instead_of_blend() ? WUFFS_BASE__PIXEL_BLEND__SRC : WUFFS_BASE__PIXEL_BLEND__SRC_OVER;

    wuffs_base__status frameStatus = dec->decode_frame(&pb, &io, blend, workbufSlice, nullptr);
    if (frameStatus.repr != nullptr && frameStatus.repr != wuffs_base__note__end_of_data) {
      if (result.frames.empty()) {
        return fail(frameStatus.repr);
      }
      break;
    }

    DecodedRasterFrame frame;
    frame.rgba.assign(canvas.begin(), canvas.end());
    frame.durationMs = clampGifDurationMs(fc.duration());
    cumulativeBytes += canvasBytes;
    result.frames.push_back(std::move(frame));

    prevDisposal = currentDisposal;
    prevBounds = fc.bounds();

    if (static_cast<int>(result.frames.size()) >= maxFrames || cumulativeBytes >= maxRgbaBytes) {
      result.truncated = true;
      break;
    }

    if (frameStatus.repr == wuffs_base__note__end_of_data) {
      break;
    }
  }

  if (result.frames.empty()) {
    return fail("GIF produced no frames");
  }
  return result;
}
