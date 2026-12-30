#include "render/core/thumbnail_pipeline.h"
#include "render/core/color_profile.h"

#include "core/files/directory_scanner.h"
#include "core/freedesktop_thumbnails.h"
#include "protocols/async_file_writer.h"
#include "core/log.h"
#include "core/sys/sys.h"
#include "protocols/xdg_dirs.h"
#include "render/core/codec_libraries.h"
#include "render/core/image_decoder.h"
#include "render/core/image_file_loader.h"
#include "render/core/image_orientation.h"
#include "render/core/raw_preview.h"
#include "util/file_utils.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <stb/stb_image_resize2.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace thumbnail_pipeline {

  namespace {

    constexpr float kThumbnailWebPQuality = 82.0F;
    constexpr int kMaxCachedPx = 512;
    constexpr std::string_view kThumbnailCacheVersion = "thumbnail-service-v4";
    constexpr float kCopyWebPQuality = 92.0F;
    constexpr std::string_view kCopyCacheVersion = "small-copy-v1";
    constexpr Logger kLog("thumbnail");
    constexpr std::array<std::string_view, 5> kWuffsExtensions = {".png", ".jpg", ".jpeg", ".gif", ".bmp"};

    std::string lowerExtension(const std::string& path) {
      std::string ext = std::filesystem::path(path).extension().string();
      std::ranges::transform(ext, ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      return ext;
    }

    bool decodesInProcess(const std::string& path) { return std::ranges::contains(kWuffsExtensions, lowerExtension(path)); }

    std::filesystem::path thumbnailCacheDir() {
      if (const std::string cache = xdg::cacheHome(); !cache.empty()) {
        return std::filesystem::path(cache) / "andromeda" / "shell" / "thumbnails";
      }
      return std::filesystem::path("/tmp") / "andromeda" / "shell" / "thumbnails";
    }

    std::uint64_t fnv1a64(std::string_view text) {
      std::uint64_t hash = 14695981039346656037ULL;
      for (char ch : text) {
        hash ^= static_cast<std::uint64_t>(static_cast<unsigned char>(ch));
        hash *= 1099511628211ULL;
      }
      return hash;
    }

    std::string hex64(std::uint64_t value) {
      static constexpr char kDigits[] = "0123456789abcdef";
      std::string out(16, '0');
      for (int i = 15; i >= 0; --i) {
        out[static_cast<std::size_t>(i)] = kDigits[value & 0xF];
        value >>= 4;
      }
      return out;
    }

    std::optional<std::filesystem::path> cachePathForSource(
        const std::string& sourcePath, int targetPx, std::string_view version = kThumbnailCacheVersion
    ) {
      namespace fs = std::filesystem;
      std::error_code ec;
      const auto size = fs::file_size(sourcePath, ec);
      if (ec) {
        return std::nullopt;
      }
      const auto mtime = fs::last_write_time(sourcePath, ec);
      if (ec) {
        return std::nullopt;
      }
      const auto ticks = mtime.time_since_epoch().count();
      const std::string key = sourcePath + '\n' + std::to_string(size) + '\n'
          + std::to_string(static_cast<long long>(ticks)) + '\n' + std::to_string(targetPx) + '\n'
          + std::string(version);
      return thumbnailCacheDir() / (hex64(fnv1a64(key)) + ".webp");
    }

    bool writeFile(const std::filesystem::path& path, const std::uint8_t* data, std::size_t size) {
      // Readers on other threads see the whole file or none.
      return andromeda::writeFileReplacing(path, std::string_view(reinterpret_cast<const char*>(data), size));
    }

    std::vector<std::uint8_t> rgbaToRgb(const std::vector<std::uint8_t>& rgba) {
      const std::size_t pixelCount = rgba.size() / 4;
      std::vector<std::uint8_t> rgb(pixelCount * 3);
      for (std::size_t i = 0; i < pixelCount; ++i) {
        rgb[i * 3 + 0] = rgba[i * 4 + 0];
        rgb[i * 3 + 1] = rgba[i * 4 + 1];
        rgb[i * 3 + 2] = rgba[i * 4 + 2];
      }
      return rgb;
    }

    std::vector<std::uint8_t> rgbToRgba(const std::vector<std::uint8_t>& rgb) {
      const std::size_t pixelCount = rgb.size() / 3;
      std::vector<std::uint8_t> rgba(pixelCount * 4);
      for (std::size_t i = 0; i < pixelCount; ++i) {
        rgba[i * 4 + 0] = rgb[i * 3 + 0];
        rgba[i * 4 + 1] = rgb[i * 3 + 1];
        rgba[i * 4 + 2] = rgb[i * 3 + 2];
        rgba[i * 4 + 3] = 255;
      }
      return rgba;
    }

    // Each channel by itself, alpha too: the RGB is what a resize without the alpha gives.
    bool resizeThumbnail(std::vector<std::uint8_t>& rgba, int& width, int& height, int targetPx) {
      const int maxDim = std::max(width, height);
      if (maxDim <= targetPx || width <= 0 || height <= 0) {
        return true;
      }
      const float scale = static_cast<float>(targetPx) / static_cast<float>(maxDim);
      const int resizedW = std::max(1, static_cast<int>(std::lround(static_cast<float>(width) * scale)));
      const int resizedH = std::max(1, static_cast<int>(std::lround(static_cast<float>(height) * scale)));
      std::vector<std::uint8_t> out(static_cast<std::size_t>(resizedW) * static_cast<std::size_t>(resizedH) * 4);
      if (stbir_resize_uint8_linear(rgba.data(), width, height, 0, out.data(), resizedW, resizedH, 0, STBIR_4CHANNEL)
          == nullptr) {
        return false;
      }
      rgba = std::move(out);
      width = resizedW;
      height = resizedH;
      return true;
    }

    // Full-size pixels in memory at once, over all threads: four 12 megapixel photos. A larger picture waits until it is
    // the only one; a small one never waits.
    class DecodeRoom {
    public:
      DecodeRoom() = default;
      ~DecodeRoom() {
        if (m_taken > 0) {
          {
            const std::scoped_lock lock(s_mutex);
            s_used -= m_taken;
          }
          s_freed.notify_all();
        }
      }
      DecodeRoom(const DecodeRoom&) = delete;
      DecodeRoom& operator=(const DecodeRoom&) = delete;

      void take(std::uint64_t pixels) {
        if (pixels <= kSmall || m_taken > 0) {
          return;
        }
        std::unique_lock lock(s_mutex);
        s_freed.wait(lock, [pixels] { return s_used == 0 || s_used + pixels <= kMost; });
        s_used += pixels;
        m_taken = pixels;
      }

    private:
      static constexpr std::uint64_t kMost = 50'000'000;
      static constexpr std::uint64_t kSmall = 1'000'000;
      static inline std::mutex s_mutex;
      static inline std::condition_variable s_freed;
      static inline std::uint64_t s_used = 0;
      std::uint64_t m_taken = 0;
    };

    // Decodes and fits to targetPx; the RGB pass drops alpha, as the WebP cache does.
    using Decoder =
        std::expected<DecodedRasterImage, std::string> (*)(const std::uint8_t*, std::size_t, const DecodeOptions&);

    std::optional<std::vector<std::uint8_t>> decodeFitted(
        const std::vector<std::uint8_t>& bytes, int targetPx, int& width, int& height, Decoder decode = decodeWuffsImage,
        ImageOrientation still = ImageOrientation::Normal
    ) {
      if (bytes.empty()) {
        return std::nullopt;
      }
      std::vector<std::uint8_t> rgba;
      {
        DecodeRoom room;
        // Twice the size: the resize to the exact size decides how the thumbnail looks.
        auto decoded = decodeLargeJpegReduced(bytes.data(), bytes.size(), targetPx * 2);
        if (!decoded) {
          auto whole = decode(
              bytes.data(), bytes.size(),
              {.applyOrientation = false, .beforePixels = [&room](std::uint64_t pixels) { room.take(pixels); }}
          );
          if (whole) {
            decoded = std::move(*whole);
          }
        }
        if (!decoded || !resizeThumbnail(decoded->pixels, decoded->width, decoded->height, targetPx)) {
          return std::nullopt;
        }
        rgba = std::move(decoded->pixels);
        width = decoded->width;
        height = decoded->height;
      }
      applyImageOrientation(rgba, width, height, exifOrientation(bytes.data(), bytes.size()));
      applyImageOrientation(rgba, width, height, still);
      auto rgb = rgbaToRgb(rgba);
      convertToSrgb(bytes.data(), bytes.size(), rgb, 3); // small by now, so it costs next to nothing
      return rgb;
    }

    std::optional<Pixels> fromFile(const std::filesystem::path& file, int targetPx) {
      Pixels out;
      auto rgb = decodeFitted(FileUtils::readBinaryFile(file.string()), targetPx, out.width, out.height);
      if (!rgb) {
        return std::nullopt;
      }
      out.rgba = rgbToRgba(*rgb);
      return out;
    }

    std::optional<Pixels> fromCache(const std::filesystem::path& cachePath) {
      const auto bytes = FileUtils::readBinaryFile(cachePath.string());
      if (bytes.empty()) {
        return std::nullopt;
      }
      std::error_code ec;
      if (auto cached = decodeRasterImage(bytes.data(), bytes.size())) {
        std::filesystem::last_write_time(cachePath, std::filesystem::file_time_type::clock::now(), ec); // LRU
        return Pixels{.rgba = std::move(cached->pixels), .width = cached->width, .height = cached->height};
      }
      std::filesystem::remove(cachePath, ec);
      return std::nullopt;
    }

    // A decode's pixels as the service takes them, and in the disk cache for the next time.
    Pixels finished(const std::string& path, int targetPx, const std::vector<std::uint8_t>& rgb, Pixels out) {
      // Only thumbnail sizes go to the disk cache: encoding a stage-size (Gallery) decode costs more than decoding again.
      if (const auto cachePath = targetPx <= kMaxCachedPx ? cachePathForSource(path, targetPx) : std::nullopt) {
        std::uint8_t* encoded = nullptr;
        const std::size_t encodedSize =
            webp().WebPEncodeRGB(rgb.data(), out.width, out.height, out.width * 3, kThumbnailWebPQuality, &encoded);
        if (encoded != nullptr && encodedSize > 0) {
          (void)writeFile(*cachePath, encoded, encodedSize);
          webp().WebPFree(encoded);
        }
      }
      out.rgba = rgbToRgba(rgb);
      return out;
    }

  } // namespace

  std::optional<Pixels> resolve(const std::string& path, int targetPx, const Generator& generate) {
    // An image takes only a large enough shared entry; a smaller one would look worse than its own decode.
    if (const auto shared = freedesktop_thumbnails::lookup(path, targetPx, !DirectoryScanner::isImagePath(path))) {
      if (auto pixels = fromFile(*shared, targetPx)) {
        return pixels;
      }
    }
    if (const auto cachePath = cachePathForSource(path, targetPx)) {
      if (auto cached = fromCache(*cachePath)) {
        return cached;
      }
    }
    return generate ? generate(path, targetPx) : std::nullopt;
  }

  std::optional<Pixels> generate(const std::string& path, int targetPx) {
    bool none = false;
    return generateOrNone(path, targetPx, none);
  }

  std::optional<Pixels> generateOrNone(const std::string& path, int targetPx, bool& noThumbnailer) {
    return generateWith(path, targetPx, [](const std::string& file, int px) {
      return freedesktop_thumbnails::knownFailure(file) ? freedesktop_thumbnails::Answer::Failed
                                                        : freedesktop_thumbnails::generate(file, px);
    }, &noThumbnailer);
  }

  std::optional<Pixels> generateHere(const std::string& path, int targetPx) {
    Pixels out;
    std::optional<std::vector<std::uint8_t>> rgb;
    if (decodesInProcess(path)) {
      rgb = decodeFitted(FileUtils::readBinaryFile(path), targetPx, out.width, out.height);
    } else if (raw_preview::isRaw(path)) {
      if (const auto taken = raw_preview::read(path)) {
        rgb = decodeFitted(taken->jpeg, targetPx, out.width, out.height, decodeWuffsImage, taken->orientation);
      }
    }
    return rgb ? std::optional(finished(path, targetPx, *rgb, std::move(out))) : std::nullopt;
  }

  std::optional<Pixels> generateWith(const std::string& path, int targetPx, const Thumbnailer& thumbnailer, bool* noThumbnailer) {
    if (auto here = generateHere(path, targetPx)) {
      return here;
    }
    using freedesktop_thumbnails::Answer;
    const Answer answer = thumbnailer ? thumbnailer(path, targetPx) : Answer::None;
    if (noThumbnailer != nullptr) {
      *noThumbnailer = answer == Answer::None;
    }
    if (answer == Answer::Ready) {
      const auto made = freedesktop_thumbnails::lookup(path, targetPx);
      return made ? fromFile(*made, targetPx) : std::nullopt;
    }
    // librsvg draws an SVG wallpaper in process as it is, so its tile does not need a thumbnailer either.
    if (lowerExtension(path) == ".svg") {
      auto drawn = loadImageFile(path, targetPx);
      return drawn ? std::optional(finished(
                         path, targetPx, rgbaToRgb(drawn->rgba), {.rgba = {}, .width = drawn->width, .height = drawn->height}
                     ))
                   : std::nullopt;
    }
    // Without a Thumbnailer1 a WebP (common for wallpapers) still decodes in process, by libwebp only.
    if (answer == Answer::Failed || lowerExtension(path) != ".webp") {
      return std::nullopt;
    }
    kLog.info("no thumbnailer for {}; decoding the WebP in process", path);
    Pixels out;
    const auto rgb = decodeFitted(FileUtils::readBinaryFile(path), targetPx, out.width, out.height, decodeWebPImage);
    return rgb ? std::optional(finished(path, targetPx, *rgb, std::move(out))) : std::nullopt;
  }

  std::optional<std::filesystem::path> copyPath(const std::string& path, int targetPx) {
    return cachePathForSource(path, targetPx, kCopyCacheVersion);
  }

  std::optional<Pixels> readCopy(const std::filesystem::path& copy) { return fromCache(copy); }

  void writeCopy(const std::filesystem::path& copy, const std::vector<std::uint8_t>& rgba, int width, int height) {
    if (width <= 0 || height <= 0) {
      return;
    }
    std::uint8_t* encoded = nullptr;
    const std::size_t size = webp().WebPEncodeRGBA(rgba.data(), width, height, width * 4, kCopyWebPQuality, &encoded);
    if (encoded != nullptr && size > 0) {
      (void)writeFile(copy, encoded, size);
    }
    if (encoded != nullptr) {
      webp().WebPFree(encoded);
    }
  }

  void pruneCache() {
    namespace fs = std::filesystem;
    constexpr std::uintmax_t kMaxBytes = 1ULL << 30;
    constexpr std::uintmax_t kTargetBytes = 768ULL << 20;
    const auto cutoff = fs::file_time_type::clock::now() - std::chrono::days(90);
    struct Entry {
      fs::path path;
      fs::file_time_type used;
      std::uintmax_t bytes;
    };
    // Every app start calls this; the walk stats each cached file, so it runs at most once a day.
    const fs::path stamp = thumbnailCacheDir() / ".pruned";
    std::error_code ec;
    if (const auto last = fs::last_write_time(stamp, ec); !ec && fs::file_time_type::clock::now() - last < std::chrono::days(1)) {
      return;
    }
    if (!fs::exists(thumbnailCacheDir(), ec) || !writeFile(stamp, nullptr, 0)) {
      return;
    }
    std::vector<Entry> kept;
    std::uintmax_t total = 0;
    for (fs::directory_iterator it(thumbnailCacheDir(), ec), end; !ec && it != end; it.increment(ec)) {
      std::error_code e2;
      const auto used = it->last_write_time(e2);
      const auto bytes = it->file_size(e2);
      if (e2) {
        continue;
      }
      if (used < cutoff) {
        fs::remove(it->path(), e2);
        continue;
      }
      kept.push_back({it->path(), used, bytes});
      total += bytes;
    }
    if (total <= kMaxBytes) {
      return;
    }
    std::ranges::sort(kept, {}, &Entry::used);
    for (const Entry& e : kept) {
      if (total <= kTargetBytes) {
        break;
      }
      std::error_code e2;
      if (fs::remove(e.path, e2)) {
        total -= e.bytes;
      }
    }
  }

} // namespace thumbnail_pipeline
