#include "render/core/image_encoder.h"

#include "core/parallel_parts.h"
#include "render/core/codec_libraries.h"

#include <cstdlib>
#include <zlib.h>

namespace {
  constexpr int kPngZlibLevel = 3;

  // For the stb PNG writers: stb's own deflate takes ~0.5 s for a 1080p screenshot, zlib level 3 several times less.
  unsigned char* zlibCompress(unsigned char* data, int dataLen, int* outLen, int /*quality*/) {
    uLongf size = compressBound(static_cast<uLong>(dataLen));
    auto* out = static_cast<unsigned char*>(std::malloc(size));
    if (out == nullptr || compress2(out, &size, data, static_cast<uLong>(dataLen), kPngZlibLevel) != Z_OK) {
      std::free(out);
      return nullptr;
    }
    *outLen = static_cast<int>(size);
    return out;
  }
} // namespace

#define STBIW_ZLIB_COMPRESS zlibCompress
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb/stb_image_write.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <jxl/color_encoding.h>
#include <jxl/types.h>
#include <limits>
#include <memory>
#include <new>
#include <system_error>
#include <utility>

namespace {

  // Paeth on every row: stb's default tries all 5 filters per row, about 5x the filter cost for a few % of size.
  [[maybe_unused]] const bool kPngFilterForced = (stbi_write_force_png_filter = 4, true);

  constexpr int kLosslessQuality = 100;
  // JPEG stores dimensions as 16-bit fields.
  constexpr int kJpegMaxDimension = 65535;

  void setError(std::string* errorOut, std::string message) {
    if (errorOut != nullptr) {
      *errorOut = std::move(message);
    }
  }

  // Same mapping as libjxl's JxlEncoderDistanceFromQuality, which only exists from libjxl 0.9;
  // the decoder side builds against 0.7, so keep the encoder on the 0.7 API too.
  [[nodiscard]] float jxlDistanceFromQuality(int quality) {
    const float q = static_cast<float>(std::clamp(quality, 1, 100));
    if (q >= 30.0F) {
      return 0.1F + ((100.0F - q) * 0.09F);
    }
    return 6.4F + (std::pow(2.5F, (30.0F - q) / 5.0F) / 6.25F);
  }

  [[nodiscard]] bool validInput(const std::uint8_t* rgba, int width, int height, std::string* errorOut) {
    if (rgba == nullptr || width <= 0 || height <= 0) {
      setError(errorOut, "invalid image");
      return false;
    }
    return true;
  }

  void appendBytes(void* context, void* data, int size) {
    auto* out = static_cast<std::vector<std::uint8_t>*>(context);
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    out->insert(out->end(), bytes, bytes + size);
  }

  // A PNG's pixels are one zlib stream. It is made of horizontal strips that are compressed apart: each strip ends on a
  // full flush and only the last one is final, so their deflate output joins byte by byte. The strips follow from the
  // picture's size alone, so the thread count never changes the bytes.
  constexpr std::size_t kPngStripBytes = 1U << 20;
  constexpr std::size_t kPngMaxThreads = 8;
  constexpr std::uint8_t kPaeth = 4;

  struct PngStrip {
    std::size_t firstRow = 0;
    std::size_t rows = 0;
    std::unique_ptr<std::uint8_t[]> line;
    std::unique_ptr<std::uint8_t[]> packed;
    std::size_t capacity = 0;
    std::size_t size = 0;
    uLong adler = 0;
    int status = Z_OK;
  };

  [[nodiscard]] std::uint8_t paethPredictor(int left, int up, int upLeft) {
    const int fromLeft = std::abs(up - upLeft);
    const int fromUp = std::abs(left - upLeft);
    const int fromUpLeft = std::abs(left + up - 2 * upLeft);
    if (fromLeft <= fromUp && fromLeft <= fromUpLeft) {
      return static_cast<std::uint8_t>(left);
    }
    return static_cast<std::uint8_t>(fromUp <= fromUpLeft ? up : upLeft);
  }

  // The filter byte and row `y` under PNG's Paeth filter, the one that the stb writers are set to.
  void filterRow(const std::uint8_t* rgba, std::size_t stride, std::size_t y, std::uint8_t* out) {
    const std::uint8_t* row = rgba + y * stride;
    *out++ = kPaeth;
    if (y == 0) {
      // With no row above, Paeth predicts the left pixel.
      for (std::size_t x = 0; x < stride; ++x) {
        out[x] = static_cast<std::uint8_t>(row[x] - (x < 4 ? 0 : row[x - 4]));
      }
      return;
    }
    const std::uint8_t* above = row - stride;
    for (std::size_t x = 0; x < 4; ++x) {
      out[x] = static_cast<std::uint8_t>(row[x] - above[x]);
    }
    for (std::size_t x = 4; x < stride; ++x) {
      out[x] = static_cast<std::uint8_t>(row[x] - paethPredictor(row[x - 4], above[x], above[x - 4]));
    }
  }

  // Runs on a worker thread: allocates only inside zlib, which reports failure as a status.
  void compressStrip(const std::uint8_t* rgba, std::size_t stride, bool last, PngStrip& strip) {
    z_stream stream{};
    // Negative window bits: raw deflate, the zlib header and checksum belong to the joined stream.
    strip.status = deflateInit2(&stream, kPngZlibLevel, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
    if (strip.status != Z_OK) {
      return;
    }
    const auto lineBytes = static_cast<uInt>(stride + 1);
    stream.next_out = strip.packed.get();
    stream.avail_out = static_cast<uInt>(strip.capacity);
    strip.adler = adler32(0, nullptr, 0);
    for (std::size_t i = 0; i < strip.rows; ++i) {
      filterRow(rgba, stride, strip.firstRow + i, strip.line.get());
      strip.adler = adler32(strip.adler, strip.line.get(), lineBytes);
      stream.next_in = strip.line.get();
      stream.avail_in = lineBytes;
      const bool end = i + 1 == strip.rows;
      const int flush = !end ? Z_NO_FLUSH : (last ? Z_FINISH : Z_FULL_FLUSH);
      const int status = deflate(&stream, flush);
      // Output space left over shows that all input went in and the flush is complete.
      if (status != (flush == Z_FINISH ? Z_STREAM_END : Z_OK) || stream.avail_in != 0 || stream.avail_out == 0) {
        strip.status = Z_BUF_ERROR;
        break;
      }
    }
    strip.size = strip.capacity - stream.avail_out;
    deflateEnd(&stream);
  }

  void appendBigEndian(std::vector<std::uint8_t>& out, std::uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8) {
      out.push_back(static_cast<std::uint8_t>(value >> shift));
    }
  }

  // A chunk's length covers its data alone, its CRC the type and the data.
  [[nodiscard]] std::size_t beginChunk(std::vector<std::uint8_t>& out, const char (&type)[5], std::size_t length) {
    appendBigEndian(out, static_cast<std::uint32_t>(length));
    const std::size_t start = out.size();
    out.insert(out.end(), type, type + 4);
    return start;
  }

  void endChunk(std::vector<std::uint8_t>& out, std::size_t start) {
    const uLong crc = crc32(0, out.data() + start, static_cast<uInt>(out.size() - start));
    appendBigEndian(out, static_cast<std::uint32_t>(crc));
  }

  [[nodiscard]] std::vector<std::uint8_t>
  writePng(const std::uint8_t* rgba, std::size_t width, std::size_t height, std::string* errorOut) {
    const std::size_t stride = width * 4;
    const std::size_t lineBytes = stride + 1;
    const std::size_t stripRows = std::max<std::size_t>(kPngStripBytes / lineBytes, 1);

    std::vector<PngStrip> strips((height + stripRows - 1) / stripRows);
    for (std::size_t i = 0; i < strips.size(); ++i) {
      PngStrip& strip = strips[i];
      strip.firstRow = i * stripRows;
      strip.rows = std::min(stripRows, height - strip.firstRow);
      // compressBound covers one finished stream; the margin covers the flush marker.
      strip.capacity = compressBound(static_cast<uLong>(strip.rows * lineBytes)) + 64;
      strip.line = std::make_unique_for_overwrite<std::uint8_t[]>(lineBytes);
      strip.packed = std::make_unique_for_overwrite<std::uint8_t[]>(strip.capacity);
    }

    const std::size_t threads = std::min(
        {std::max<std::size_t>(std::thread::hardware_concurrency(), 1), kPngMaxThreads, strips.size()}
    );
    std::atomic<std::size_t> next{0};
    // A strip's cost follows its content, so each thread takes the next strip when it is free.
    parallelParts(threads, threads, [&](std::size_t, std::size_t) {
      for (std::size_t i = next++; i < strips.size(); i = next++) {
        compressStrip(rgba, stride, i + 1 == strips.size(), strips[i]);
      }
    });

    std::size_t deflated = 0;
    uLong adler = adler32(0, nullptr, 0);
    for (const PngStrip& strip : strips) {
      if (strip.status != Z_OK) {
        setError(errorOut, strip.status == Z_MEM_ERROR ? "out of memory" : "PNG encode failed");
        return {};
      }
      deflated += strip.size;
      adler = adler32_combine(adler, strip.adler, static_cast<z_off_t>(strip.rows * lineBytes));
    }
    // The zlib stream: two header bytes, the strips, the checksum.
    const std::size_t dataBytes = 2 + deflated + 4;
    if (dataBytes > std::numeric_limits<std::int32_t>::max()) {
      setError(errorOut, "image too large for PNG");
      return {};
    }

    constexpr std::uint8_t kSignature[] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    constexpr std::size_t kHeaderBytes = 13;
    constexpr std::size_t kChunkFrame = 12;
    std::vector<std::uint8_t> out;
    out.reserve(sizeof(kSignature) + 3 * kChunkFrame + kHeaderBytes + dataBytes);
    out.insert(out.end(), std::begin(kSignature), std::end(kSignature));

    std::size_t chunk = beginChunk(out, "IHDR", kHeaderBytes);
    appendBigEndian(out, static_cast<std::uint32_t>(width));
    appendBigEndian(out, static_cast<std::uint32_t>(height));
    // 8 bits per channel, RGBA, deflate, adaptive filtering, not interlaced.
    out.insert(out.end(), {8, 6, 0, 0, 0});
    endChunk(out, chunk);

    chunk = beginChunk(out, "IDAT", dataBytes);
    // Deflate with a 32 KiB window, fast level.
    out.insert(out.end(), {0x78, 0x5e});
    for (PngStrip& strip : strips) {
      out.insert(out.end(), strip.packed.get(), strip.packed.get() + strip.size);
      strip.packed.reset();
    }
    appendBigEndian(out, static_cast<std::uint32_t>(adler));
    endChunk(out, chunk);

    chunk = beginChunk(out, "IEND", 0);
    endChunk(out, chunk);
    return out;
  }

} // namespace

std::vector<std::uint8_t> encodePng(const std::uint8_t* rgba, int width, int height, std::string* errorOut) {
  if (!validInput(rgba, width, height, errorOut)) {
    return {};
  }
  const auto columns = static_cast<std::uint64_t>(width);
  const auto rows = static_cast<std::uint64_t>(height);
  if (columns > std::numeric_limits<std::int32_t>::max() / 4 / rows) {
    setError(errorOut, "image too large for PNG");
    return {};
  }

  // Both reasons fit a string's inline storage, so reporting them needs no memory.
  try {
    return writePng(rgba, columns, rows, errorOut);
  } catch (const std::bad_alloc&) {
    setError(errorOut, "out of memory");
  } catch (const std::system_error&) {
    setError(errorOut, "no thread");
  }
  return {};
}

std::vector<std::uint8_t>
encodeJpeg(const std::uint8_t* rgba, int width, int height, int quality, std::string* errorOut) {
  if (!validInput(rgba, width, height, errorOut)) {
    return {};
  }
  if (width > kJpegMaxDimension || height > kJpegMaxDimension) {
    setError(errorOut, "image too large for JPEG");
    return {};
  }

  // The stb JPEG writer reads the first three of `comp` channels, so RGBA input drops alpha without a copy.
  std::vector<std::uint8_t> out;
  if (stbi_write_jpg_to_func(appendBytes, &out, width, height, 4, rgba, std::clamp(quality, 1, 100)) == 0
      || out.empty()) {
    setError(errorOut, "JPEG encode failed");
    return {};
  }
  return out;
}

std::vector<std::uint8_t>
encodeWebp(const std::uint8_t* rgba, int width, int height, int quality, std::string* errorOut) {
  if (!validInput(rgba, width, height, errorOut)) {
    return {};
  }
  if (width > WEBP_MAX_DIMENSION || height > WEBP_MAX_DIMENSION) {
    setError(errorOut, "image too large for WebP");
    return {};
  }

  std::uint8_t* encoded = nullptr;
  const std::size_t encodedSize = quality >= kLosslessQuality
      ? webp().WebPEncodeLosslessRGBA(rgba, width, height, width * 4, &encoded)
      : webp().WebPEncodeRGBA(
            rgba, width, height, width * 4, static_cast<float>(std::clamp(quality, 1, 100)), &encoded
        );
  if (encoded == nullptr || encodedSize == 0) {
    webp().WebPFree(encoded);
    setError(errorOut, "WebP encode failed");
    return {};
  }

  std::vector<std::uint8_t> out(encoded, encoded + encodedSize);
  webp().WebPFree(encoded);
  return out;
}

std::vector<std::uint8_t>
encodeJxl(const std::uint8_t* rgba, int width, int height, int quality, std::string* errorOut) {
  if (!validInput(rgba, width, height, errorOut)) {
    return {};
  }

  auto encoder = codec_libraries::JxlEncoderHandle(jxl().JxlEncoderCreate(nullptr));
  auto runner = codec_libraries::JxlRunnerHandle(jxlThreads().JxlResizableParallelRunnerCreate(nullptr));
  if (encoder == nullptr || runner == nullptr) {
    setError(errorOut, "libjxl: failed to create encoder");
    return {};
  }

  const auto xsize = static_cast<std::uint32_t>(width);
  const auto ysize = static_cast<std::uint32_t>(height);
  jxlThreads().JxlResizableParallelRunnerSetThreads(
      runner.get(), jxlThreads().JxlResizableParallelRunnerSuggestThreads(xsize, ysize)
  );
  if (jxl().JxlEncoderSetParallelRunner(encoder.get(), jxlThreads().JxlResizableParallelRunner, runner.get())
      != JXL_ENC_SUCCESS) {
    setError(errorOut, "libjxl: failed to configure encoder");
    return {};
  }

  const bool lossless = quality >= kLosslessQuality;

  JxlBasicInfo info;
  jxl().JxlEncoderInitBasicInfo(&info);
  info.xsize = xsize;
  info.ysize = ysize;
  info.bits_per_sample = 8;
  info.num_color_channels = 3;
  info.num_extra_channels = 1;
  info.alpha_bits = 8;
  // Lossless output must keep the original sRGB samples; lossy output encodes in XYB.
  info.uses_original_profile = lossless ? JXL_TRUE : JXL_FALSE;

  JxlColorEncoding color;
  jxl().JxlColorEncodingSetToSRGB(&color, JXL_FALSE);

  if (jxl().JxlEncoderSetBasicInfo(encoder.get(), &info) != JXL_ENC_SUCCESS
      || jxl().JxlEncoderSetColorEncoding(encoder.get(), &color) != JXL_ENC_SUCCESS) {
    setError(errorOut, "libjxl: failed to set image header");
    return {};
  }

  JxlEncoderFrameSettings* settings = jxl().JxlEncoderFrameSettingsCreate(encoder.get(), nullptr);
  if (settings == nullptr) {
    setError(errorOut, "libjxl: failed to create frame settings");
    return {};
  }
  const JxlEncoderStatus frameStatus = lossless
      ? jxl().JxlEncoderSetFrameLossless(settings, JXL_TRUE)
      : jxl().JxlEncoderSetFrameDistance(settings, jxlDistanceFromQuality(quality));
  if (frameStatus != JXL_ENC_SUCCESS) {
    setError(errorOut, "libjxl: failed to set frame quality");
    return {};
  }

  constexpr JxlPixelFormat kFormat{4, JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0};
  const std::size_t pixelBytes = static_cast<std::size_t>(xsize) * ysize * 4;
  if (jxl().JxlEncoderAddImageFrame(settings, &kFormat, rgba, pixelBytes) != JXL_ENC_SUCCESS) {
    setError(errorOut, "libjxl: failed to add image frame");
    return {};
  }
  jxl().JxlEncoderCloseInput(encoder.get());

  std::vector<std::uint8_t> out(std::max<std::size_t>(pixelBytes / 8, 64 * 1024));
  std::uint8_t* next = out.data();
  std::size_t available = out.size();
  for (;;) {
    const JxlEncoderStatus status = jxl().JxlEncoderProcessOutput(encoder.get(), &next, &available);
    if (status == JXL_ENC_SUCCESS) {
      break;
    }
    if (status != JXL_ENC_NEED_MORE_OUTPUT) {
      setError(errorOut, "JPEG XL encode failed");
      return {};
    }
    const auto written = static_cast<std::size_t>(next - out.data());
    out.resize(out.size() * 2);
    next = out.data() + written;
    available = out.size() - written;
  }
  out.resize(static_cast<std::size_t>(next - out.data()));
  return out;
}
