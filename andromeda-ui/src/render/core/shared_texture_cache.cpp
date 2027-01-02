#include "render/core/shared_texture_cache.h"

#include "core/blocking_pool.h"
#include "core/log.h"
#include "core/sys/sys.h"
#include "protocols/async_file_writer.h"
#include "protocols/xdg_dirs.h"
#include "render/backend/render_backend.h"
#include "render/core/box_blur.h"
#include "render/core/color.h"
#include "render/core/image_file_loader.h"
#include "render/core/image_source_log.h"
#include "render/core/texture_manager.h"
#include "render/gl_shared_context.h"
#include "render/programs/wallpaper_sampling_glsl.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace {
  constexpr Logger kLog("texcache");

  // A disk that is asleep or gone holds a read for much longer than the largest picture needs.
  constexpr std::chrono::milliseconds kSavedReadLimit{1000};

  // Keeps the first channel of each RGBA pixel, packed tightly.
  void packFirstChannel(std::vector<std::uint8_t>& rgba, int width, int height) {
    const std::size_t pixelCount = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    for (std::size_t pixel = 0; pixel < pixelCount; ++pixel) {
      rgba[pixel] = rgba[pixel * 4U];
    }
    rgba.resize(pixelCount);
  }

  [[nodiscard]] bool allOpaque(const std::vector<std::uint8_t>& rgba) {
    for (std::size_t index = 3; index < rgba.size(); index += 4) {
      if (rgba[index] != 0xFF) {
        return false;
      }
    }
    return true;
  }

  constexpr int kBlurredMaxSide = 1024;

  // A large image reduced for its coverage is kept on disk, so the next start (the login wallpaper of the shell and
  // the lock) reads the reduced pixels instead of decoding the source again (~500 ms for 16 MP on an HD 520 laptop).
  // Pixels are RGBA before any blur. The key holds the source's size and mtime, so an edited file misses.
  namespace pixel_cache {
    constexpr std::uint32_t kMagic = 0x31435444U;
    constexpr std::size_t kMaxFiles = 4;

    struct Header {
      std::uint32_t magic = kMagic;
      std::int32_t width = 0;
      std::int32_t height = 0;
      std::int32_t sourceWidth = 0;
      std::int32_t sourceHeight = 0;
      std::uint32_t opaque = 0;
    };

    std::filesystem::path directory() {
      if (const std::string cache = xdg::cacheHome(); !cache.empty()) {
        return std::filesystem::path(cache) / "andromeda" / "textures";
      }
      return {};
    }

    std::optional<std::filesystem::path> fileFor(const std::string& path, TextureCoverage coverage) {
      struct stat info {};
      if (path.empty() || path.front() != '/' || coverage.empty() || ::stat(path.c_str(), &info) != 0) {
        return std::nullopt;
      }
      const std::filesystem::path dir = directory();
      if (dir.empty()) {
        return std::nullopt;
      }
      std::uint64_t hash = 14695981039346656037ULL;
      const auto mix = [&hash](const void* data, std::size_t size) {
        for (std::size_t i = 0; i < size; ++i) {
          hash = (hash ^ static_cast<const std::uint8_t*>(data)[i]) * 1099511628211ULL;
        }
      };
      mix(path.data(), path.size());
      const std::int64_t fields[] = {
          // ctime and the inode change on every write or replacement, even when a copy keeps the old mtime.
          static_cast<std::int64_t>(info.st_dev), static_cast<std::int64_t>(info.st_ino), info.st_size,
          sys::ctimeNs(info), coverage.width, coverage.height, coverage.centerCrop ? 1 : 0,
      };
      mix(fields, sizeof(fields));
      return dir / std::format("{:016x}.rgba", hash);
    }

    bool read(const std::filesystem::path& file, Header& header, std::vector<std::uint8_t>& pixels) {
      std::ifstream in(file, std::ios::binary);
      if (!in.read(reinterpret_cast<char*>(&header), sizeof(header)) || header.magic != kMagic || header.width <= 0
          || header.height <= 0 || header.width > header.sourceWidth || header.height > header.sourceHeight) {
        return false;
      }
      const std::size_t size = static_cast<std::size_t>(header.width) * static_cast<std::size_t>(header.height) * 4U;
      std::error_code ec;
      // A damaged header must not size the buffer: only a file of exactly this length is used.
      if (std::filesystem::file_size(file, ec) != sizeof(header) + size || ec) {
        return false;
      }
      pixels.resize(size);
      if (!in.read(reinterpret_cast<char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()))) {
        return false;
      }
      std::filesystem::last_write_time(file, std::filesystem::file_time_type::clock::now(), ec);
      return true;
    }

    // Replaced whole, since the shell and the lock may write the same key.
    void write(const std::filesystem::path& file, const Header& header, const std::vector<std::uint8_t>& pixels) {
      if (!andromeda::writeFileReplacing(
              file, {std::string_view(reinterpret_cast<const char*>(&header), sizeof(header)),
                     std::string_view(reinterpret_cast<const char*>(pixels.data()), pixels.size())}
          )) {
        return;
      }
      std::error_code ec;
      std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> files;
      for (const auto& entry : std::filesystem::directory_iterator(file.parent_path(), ec)) {
        if (entry.path().extension() == ".rgba") {
          files.emplace_back(entry.last_write_time(ec), entry.path());
        }
      }
      if (files.size() > kMaxFiles) {
        std::ranges::sort(files, std::greater{}, &decltype(files)::value_type::first);
        for (std::size_t i = kMaxFiles; i < files.size(); ++i) {
          std::filesystem::remove(files[i].second, ec);
        }
      }
    }
  } // namespace pixel_cache

  // Number of 2x halvings that keep the image at least `coverage` on both axes.
  [[nodiscard]] int reductionLevel(int width, int height, TextureCoverage coverage) {
    if (coverage.empty() || coverage.centerCrop) {
      return 0;
    }
    int level = 0;
    while ((width >> (level + 1)) >= coverage.width && (height >> (level + 1)) >= coverage.height) {
      ++level;
    }
    return level;
  }

  // One mip step: each output pixel averages a 2x2 block, the box filter glGenerateMipmap uses. An odd last row or
  // column is dropped, matching the floor(size / 2) level dimensions. Runs in place: every write lands at or before
  // the block being read, and only on bytes no later block reads.
  void halveInPlace(std::vector<std::uint8_t>& pixels, int& width, int& height, int channels) {
    const int halfWidth = width / 2;
    const int halfHeight = height / 2;
    const auto channelCount = static_cast<std::size_t>(channels);
    const std::size_t stride = static_cast<std::size_t>(width) * channelCount;
    std::uint8_t* data = pixels.data();
    for (int y = 0; y < halfHeight; ++y) {
      const std::uint8_t* top = data + (static_cast<std::size_t>(y) * 2U * stride);
      const std::uint8_t* bottom = top + stride;
      std::uint8_t* out = data + (static_cast<std::size_t>(y) * static_cast<std::size_t>(halfWidth) * channelCount);
      for (int x = 0; x < halfWidth; ++x) {
        const std::size_t left = static_cast<std::size_t>(x) * 2U * channelCount;
        for (std::size_t c = 0; c < channelCount; ++c) {
          const std::size_t s = left + c;
          const unsigned sum = top[s] + top[s + channelCount] + bottom[s] + bottom[s + channelCount] + 2U;
          out[(static_cast<std::size_t>(x) * channelCount) + c] = static_cast<std::uint8_t>(sum >> 2U);
        }
      }
    }
    width = halfWidth;
    height = halfHeight;
    pixels.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * channelCount);
  }

  // Replaces `pixels` with what `screen` shows of the picture, blurred: an opaque canvas with its bottom row first (a
  // Frame source), only as large as the blur needs.
  void composeBlurredScreen(
      std::vector<std::uint8_t>& pixels, int& width, int& height, const SharedTextureScreen& screen
  ) {
    // Three box passes of radius r have a sigma of sqrt(r (r + 1)) canvas px. The canvas is sized so that is the
    // asked sigma, with the largest radius up to kMaxRadius that keeps it within kBlurredMaxSide. At 2, drawing the
    // canvas back cannot be told from a full-size Gaussian.
    constexpr int kMaxRadius = 2;
    const float longSide = static_cast<float>(std::max(screen.width, screen.height));
    const float minShrink = std::max(1.0F, longSide / static_cast<float>(kBlurredMaxSide));
    const float most = screen.sigma / minShrink;
    const int radius = screen.sigma > 0.0F
        ? std::clamp(static_cast<int>(std::floor(std::sqrt(most * most + 0.25F) - 0.5F)), 1, kMaxRadius)
        : 0;
    const float shrink = radius > 0
        ? std::max(minShrink, screen.sigma / std::sqrt(static_cast<float>(radius * (radius + 1))))
        : minShrink;
    const int canvasWidth = static_cast<int>(std::ceil(static_cast<float>(screen.width) / shrink));
    const int canvasHeight = static_cast<int>(std::ceil(static_cast<float>(screen.height) / shrink));

    const float imageWidth = static_cast<float>(width);
    const float imageHeight = static_cast<float>(height);
    const auto uvAt = [&](float u, float v) {
      return wallpaper_shader::wallpaperUv(
          {u, v}, static_cast<float>(screen.width), static_cast<float>(screen.height), imageWidth, imageHeight,
          screen.fillMode, screen.span
      );
    };
    // Halve the picture while a canvas pixel still spans two of its pixels, so sampling it does not alias.
    const auto start = uvAt(0.0F, 0.0F);
    const auto end = uvAt(1.0F, 1.0F);
    float step = std::min(
        std::abs(end.u - start.u) * imageWidth / static_cast<float>(canvasWidth),
        std::abs(end.v - start.v) * imageHeight / static_cast<float>(canvasHeight)
    );
    for (; step >= 2.0F && width > 1 && height > 1; step /= 2.0F) {
      halveInPlace(pixels, width, height, 4);
    }

    // Every fill mode maps each axis on its own, so a column's and a row's place are found once.
    struct Tap {
      std::size_t first = 0;
      std::size_t second = 0;
      float weight = 0.0F;
      bool inside = true;
    };
    const bool repeat = screen.fillMode == WallpaperFillMode::Repeat;
    const auto tap = [repeat](float uv, int size) {
      const bool inside = repeat || (uv >= 0.0F && uv <= 1.0F);
      if (repeat) {
        uv -= std::floor(uv);
      }
      const float at = std::clamp(uv * static_cast<float>(size) - 0.5F, 0.0F, static_cast<float>(size - 1));
      const int first = static_cast<int>(at);
      return Tap{
          .first = static_cast<std::size_t>(first),
          .second = static_cast<std::size_t>(std::min(first + 1, size - 1)),
          .weight = at - static_cast<float>(first),
          .inside = inside,
      };
    };
    std::vector<Tap> columns;
    columns.reserve(static_cast<std::size_t>(canvasWidth));
    for (int x = 0; x < canvasWidth; ++x) {
      const float u = (static_cast<float>(x) + 0.5F) / static_cast<float>(canvasWidth);
      columns.push_back(tap(uvAt(u, 0.5F).u, width));
    }
    const std::array<float, 3> fill{
        screen.fillColor.r * screen.fillColor.a * 255.0F,
        screen.fillColor.g * screen.fillColor.a * 255.0F,
        screen.fillColor.b * screen.fillColor.a * 255.0F,
    };
    const std::size_t stride = static_cast<std::size_t>(width) * 4U;
    const std::size_t canvasStride = static_cast<std::size_t>(canvasWidth) * 4U;
    std::vector<std::uint8_t> canvas(canvasStride * static_cast<std::size_t>(canvasHeight));
    for (int y = 0; y < canvasHeight; ++y) {
      const float v = (static_cast<float>(y) + 0.5F) / static_cast<float>(canvasHeight);
      const Tap row = tap(uvAt(0.5F, v).v, height);
      const std::uint8_t* upper = pixels.data() + row.first * stride;
      const std::uint8_t* lower = pixels.data() + row.second * stride;
      std::uint8_t* out = canvas.data() + static_cast<std::size_t>(canvasHeight - 1 - y) * canvasStride;
      for (const Tap& column : columns) {
        std::array<float, 4> colour{};
        if (row.inside && column.inside) {
          for (std::size_t c = 0; c < 4; ++c) {
            const float top = std::lerp(
                static_cast<float>(upper[column.first * 4U + c]), static_cast<float>(upper[column.second * 4U + c]),
                column.weight
            );
            const float bottom = std::lerp(
                static_cast<float>(lower[column.first * 4U + c]), static_cast<float>(lower[column.second * 4U + c]),
                column.weight
            );
            colour[c] = std::lerp(top, bottom, row.weight);
          }
        }
        const float cover = colour[3] / 255.0F;
        for (std::size_t c = 0; c < 3; ++c) {
          out[c] = static_cast<std::uint8_t>(std::min(colour[c] * cover + fill[c] * (1.0F - cover), 255.0F) + 0.5F);
        }
        out[3] = 255;
        out += 4;
      }
    }
    pixels = std::move(canvas);
    width = canvasWidth;
    height = canvasHeight;
    blurRgba(pixels, width, height, 2 * radius);
    saturateRgba(pixels, screen.saturation);
  }
} // namespace

std::optional<SharedTextureCache::FileIdentity> SharedTextureCache::FileIdentity::of(const std::string& path) {
  struct stat info {};
  if (::stat(path.c_str(), &info) != 0) {
    return std::nullopt;
  }
  return FileIdentity{
      .device = static_cast<std::int64_t>(info.st_dev),
      .inode = static_cast<std::int64_t>(info.st_ino),
      .size = static_cast<std::int64_t>(info.st_size),
      .changed = sys::ctimeNs(info),
  };
}

// Pixels in a file that has no name: nothing else can change or remove it, and the system frees it with this object or
// with the process.
struct SharedTextureCache::SavedPixels {
  int fd = -1;
  std::size_t size = 0;
  DecodedImage image; // without its pixels

  SavedPixels() = default;
  SavedPixels(const SavedPixels&) = delete;
  SavedPixels& operator=(const SavedPixels&) = delete;
  ~SavedPixels() {
    if (fd >= 0) {
      ::close(fd);
    }
  }

  // Null, with a warning, when the pixels cannot be kept on a disk.
  static std::shared_ptr<const SavedPixels> write(DecodedImage image) {
    const std::filesystem::path dir = pixel_cache::directory();
    std::error_code ec;
    if (dir.empty() || (std::filesystem::create_directories(dir, ec), ec) || sys::inMemoryFilesystem(dir)) {
      return nullptr;
    }
    auto saved = std::make_shared<SavedPixels>();
    std::string name = (dir / "parked.XXXXXX").string();
    saved->fd = ::mkostemp(name.data(), O_CLOEXEC);
    if (saved->fd < 0) {
      kLog.warn("cannot save the pixels of {}: errno={}", image.request.path, errno);
      return nullptr;
    }
    ::unlink(name.c_str());
    const std::vector<std::uint8_t> pixels = std::move(image.pixels);
    for (std::size_t at = 0; at < pixels.size();) {
      const ssize_t n = ::pwrite(saved->fd, pixels.data() + at, pixels.size() - at, static_cast<off_t>(at));
      if (n <= 0) {
        if (n < 0 && errno == EINTR) {
          continue;
        }
        kLog.warn("cannot save the pixels of {}: errno={}", image.request.path, errno);
        return nullptr;
      }
      at += static_cast<std::size_t>(n);
    }
    saved->size = pixels.size();
    image.pixels = {};
    saved->image = std::move(image);
    return saved;
  }

  [[nodiscard]] std::optional<DecodedImage> read() const {
    DecodedImage out = image;
    out.pixels.resize(size);
    for (std::size_t at = 0; at < size;) {
      const ssize_t n = ::pread(fd, out.pixels.data() + at, size - at, static_cast<off_t>(at));
      if (n <= 0) {
        if (n < 0 && errno == EINTR) {
          continue;
        }
        return std::nullopt;
      }
      at += static_cast<std::size_t>(n);
    }
    return out;
  }
};

LumaGrid lumaGridOnScreen(const LumaGrid& picture, int imageWidth, int imageHeight, const SharedTextureScreen& screen) {
  LumaGrid grid;
  if (picture.empty() || screen.empty() || imageWidth <= 0 || imageHeight <= 0) {
    return grid;
  }
  const int longSide = std::max(screen.width, screen.height);
  const int side = std::min(longSide, kLumaGridSide);
  grid.columns = std::max(1, screen.width * side / longSide);
  grid.rows = std::max(1, screen.height * side / longSide);
  grid.cells.reserve(static_cast<std::size_t>(grid.columns) * static_cast<std::size_t>(grid.rows));
  const Color& fill = screen.fillColor;
  const LumaGrid outside = colorLumaGrid(rgba(fill.r * fill.a, fill.g * fill.a, fill.b * fill.a));
  const bool coloured = !picture.colours.empty();
  const auto push = [&grid, coloured](const LumaGrid& from, std::size_t cell) {
    grid.cells.push_back(from.cells[cell]);
    if (coloured) {
      grid.colours.push_back(from.colours[cell]);
    }
  };
  const bool repeat = screen.fillMode == WallpaperFillMode::Repeat;
  for (int y = 0; y < grid.rows; ++y) {
    for (int x = 0; x < grid.columns; ++x) {
      auto uv = wallpaper_shader::wallpaperUv(
          {(static_cast<float>(x) + 0.5F) / static_cast<float>(grid.columns),
           (static_cast<float>(y) + 0.5F) / static_cast<float>(grid.rows)},
          static_cast<float>(screen.width), static_cast<float>(screen.height), static_cast<float>(imageWidth),
          static_cast<float>(imageHeight), screen.fillMode, screen.span
      );
      if (repeat) {
        uv = {uv.u - std::floor(uv.u), uv.v - std::floor(uv.v)};
      }
      if (uv.u < 0.0F || uv.u > 1.0F || uv.v < 0.0F || uv.v > 1.0F) {
        push(outside, 0);
        continue;
      }
      const int column = std::min(static_cast<int>(uv.u * static_cast<float>(picture.columns)), picture.columns - 1);
      const int row = std::min(static_cast<int>(uv.v * static_cast<float>(picture.rows)), picture.rows - 1);
      push(picture, static_cast<std::size_t>(row * picture.columns + column));
    }
  }
  return grid;
}

const LumaGrid&
ScreenLuma::of(const LumaGrid& picture, int imageWidth, int imageHeight, const SharedTextureScreen& screen) {
  if (imageWidth != m_imageWidth || imageHeight != m_imageHeight || screen != m_screen || picture != m_picture) {
    m_grid = lumaGridOnScreen(picture, imageWidth, imageHeight, screen);
    m_picture = picture;
    m_imageWidth = imageWidth;
    m_imageHeight = imageHeight;
    m_screen = screen;
  }
  return m_grid;
}

// ── Lease ────────────────────────────────────────────────────────────────────

SharedTextureCache::Lease::Lease(SharedTextureCache* cache, std::weak_ptr<void> lifetimeToken, std::uint64_t id)
    : m_cache(cache), m_lifetimeToken(std::move(lifetimeToken)), m_id(id) {}

SharedTextureCache::Lease::~Lease() { reset(); }

SharedTextureCache::Lease::Lease(Lease&& other) noexcept
    : m_cache(std::exchange(other.m_cache, nullptr)), m_lifetimeToken(std::move(other.m_lifetimeToken)),
      m_id(std::exchange(other.m_id, 0)) {}

SharedTextureCache::Lease& SharedTextureCache::Lease::operator=(Lease&& other) noexcept {
  if (this != &other) {
    reset();
    m_cache = std::exchange(other.m_cache, nullptr);
    m_lifetimeToken = std::move(other.m_lifetimeToken);
    m_id = std::exchange(other.m_id, 0);
  }
  return *this;
}

SharedTextureCache* SharedTextureCache::Lease::liveCache() const {
  return m_cache != nullptr && !m_lifetimeToken.expired() ? m_cache : nullptr;
}

TextureHandle SharedTextureCache::Lease::texture() const {
  const SharedTextureCache* cache = liveCache();
  const Entry* entry = cache != nullptr ? cache->findLeaseEntry(m_id) : nullptr;
  return entry != nullptr && entry->state == EntryState::Ready ? entry->handle : TextureHandle{};
}

const LumaGrid& SharedTextureCache::Lease::luma() const {
  static const LumaGrid kNone;
  const SharedTextureCache* cache = liveCache();
  const Entry* entry = cache != nullptr ? cache->findLeaseEntry(m_id) : nullptr;
  return entry != nullptr ? entry->luma : kNone;
}

SharedTextureCache::Lease::Size SharedTextureCache::Lease::size() const {
  const SharedTextureCache* cache = liveCache();
  const Entry* entry = cache != nullptr ? cache->findLeaseEntry(m_id) : nullptr;
  return entry != nullptr ? entry->size : Size{};
}

bool SharedTextureCache::Lease::landscape() const {
  const SharedTextureCache* cache = liveCache();
  const Entry* entry = cache != nullptr ? cache->findLeaseEntry(m_id) : nullptr;
  return entry != nullptr && entry->landscape;
}

bool SharedTextureCache::Lease::failed() const {
  const SharedTextureCache* cache = liveCache();
  const Entry* entry = cache != nullptr ? cache->findLeaseEntry(m_id) : nullptr;
  return entry != nullptr && entry->state == EntryState::Failed;
}

void SharedTextureCache::Lease::setCoverage(TextureCoverage coverage) {
  if (SharedTextureCache* cache = liveCache(); cache != nullptr) {
    cache->setLeaseCoverage(m_id, coverage);
  }
}

void SharedTextureCache::Lease::park() {
  if (SharedTextureCache* cache = liveCache(); cache != nullptr) {
    cache->parkLease(m_id);
  }
}

void SharedTextureCache::Lease::unpark() {
  if (SharedTextureCache* cache = liveCache(); cache != nullptr) {
    cache->unparkLease(m_id);
  }
}

void SharedTextureCache::Lease::reset() {
  if (SharedTextureCache* cache = liveCache(); cache != nullptr) {
    cache->releaseLease(m_id);
  }
  m_cache = nullptr;
  m_lifetimeToken.reset();
  m_id = 0;
}

// ── Cache ────────────────────────────────────────────────────────────────────

SharedTextureCache::SharedTextureCache() {
  if (!m_wake.valid()) {
    kLog.warn("failed to create the wake fd; wallpaper textures will never finish loading");
  }
}

SharedTextureCache::~SharedTextureCache() {
  m_lifetimeToken.reset();
  m_leases.clear();

  {
    std::scoped_lock lock(m_queueMutex);
    m_shutdown.store(true);
  }
  m_queueCv.notify_all();
  m_workers.joinAll();

  // Textures uploaded into consumer backends die with those backends' contexts. Best-effort for the shared ones: if
  // the context can't be bound (lost on resume), the GL textures are already gone.
  if (m_textureManager != nullptr && makeCurrentFor(EntryKey{})) {
    m_textureManager->cleanup();
  }

}

void SharedTextureCache::initialize(GlSharedContext* sharedGl) {
  m_sharedGl = sharedGl;
  if (m_sharedGl != nullptr) {
    m_textureManager = createDefaultTextureManager();
  }
}

SharedTextureCache::Lease SharedTextureCache::acquire(
    SharedTextureRequest request, RenderBackend* backend, std::function<void()> onChange, Parking parking
) {
  if (request.path.empty()) {
    return {};
  }
  request.coverage = effectiveCoverage(request.coverage);
  EntryKey key{.request = std::move(request), .backend = m_textureManager != nullptr ? nullptr : backend};
  if (m_textureManager == nullptr && key.backend == nullptr) {
    return {};
  }

  retainEntry(key);
  const std::uint64_t id = ++m_nextLeaseId;
  m_leases.emplace(id, LeaseRecord{.key = std::move(key), .onChange = std::move(onChange), .parking = parking});
  return Lease{this, m_lifetimeToken, id};
}

void SharedTextureCache::abandonGpuResources() noexcept {
  if (m_textureManager != nullptr) {
    m_textureManager->abandonGpuResources();
  }
  // A reset loses every context, including the per-backend ones.
  for (auto& [key, entry] : m_entries) {
    (void)key;
    if (entry.state == EntryState::Ready) {
      entry.handle = {};
      entry.state = EntryState::Loading;
    }
  }
}

void SharedTextureCache::reloadResidentTextures() {
  for (auto& [key, entry] : m_entries) {
    if (entry.state == EntryState::Loading) {
      load(key, entry);
    }
  }
}

void SharedTextureCache::retryFailed() {
  m_readAgain = m_pendingDecodes;
  for (auto& [key, entry] : m_entries) {
    if (entry.state == EntryState::Failed) {
      entry.state = EntryState::Loading;
      load(key, entry);
    }
  }
}

void SharedTextureCache::doAddPollFds(std::vector<pollfd>& fds) {
  if (!m_wake.valid()) {
    return;
  }
  fds.push_back({.fd = m_wake.pollFd(), .events = POLLIN, .revents = 0});
}

void SharedTextureCache::dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) {
  if (!m_wake.valid() || startIdx >= fds.size() || (fds[startIdx].revents & POLLIN) == 0) {
    return;
  }

  m_wake.drain();

  std::deque<DecodedImage> results;
  {
    std::scoped_lock lock(m_resultMutex);
    results = std::move(m_results);
    m_results.clear();
  }

  std::vector<EntryKey> changed;
  for (DecodedImage& image : results) {
    m_pendingDecodes.erase(image.request);
    if (m_readAgain.erase(image.request) > 0 && image.failed && hasLoadingEntry(image.request)) {
      requestDecode(image.request);
      continue;
    }
    const std::uint64_t decode = ++m_lastDecode;
    bool save = false;
    for (auto& [key, entry] : m_entries) {
      if (key.request != image.request || entry.state != EntryState::Loading
          || (entry.saved != nullptr && !entry.fromFile)) {
        continue;
      }
      const bool samePicture = entry.saved == nullptr || (image.file.has_value() && image.file == entry.saved->image.file);
      entry.fromFile = false;
      if (image.failed || !samePicture) {
        entry.state = EntryState::Failed;
      } else {
        upload(key, entry, image);
        if (entry.state == EntryState::Ready) {
          entry.reading = false;
          entry.saved.reset();
        }
        entry.decode = decode;
        save = save || (entry.state == EntryState::Ready && mayPark(key));
      }
      if (entry.state != EntryState::Loading) {
        changed.push_back(key);
      }
    }
    if (save) {
      savePixels(std::move(image), decode);
    }
  }
  notifyLeases(changed);
}

void SharedTextureCache::notifyLeases(const std::vector<EntryKey>& changed) {
  std::vector<std::uint64_t> notify;
  for (auto& [id, record] : m_leases) {
    const bool pendingChanged =
        record.pending.has_value() && std::ranges::find(changed, *record.pending) != changed.end();
    const bool switched = pendingChanged && resolvePending(record);
    if (record.onChange && (switched || std::ranges::find(changed, record.key) != changed.end())) {
      notify.push_back(id);
    }
  }
  // Coverage changes whose target was already resident switch here, so onChange stays the only way texture() changes.
  for (const std::uint64_t id : std::exchange(m_deferredSwitches, {})) {
    const auto it = m_leases.find(id);
    if (it != m_leases.end() && it->second.pending.has_value() && resolvePending(it->second) && it->second.onChange) {
      notify.push_back(id);
    }
  }
  // Callbacks may acquire or release leases, so look each one up again and call a copy.
  for (const std::uint64_t id : notify) {
    const auto it = m_leases.find(id);
    if (it == m_leases.end()) {
      continue;
    }
    const auto onChange = it->second.onChange;
    onChange();
  }
}

void SharedTextureCache::retainEntry(const EntryKey& key) {
  auto [it, inserted] = m_entries.try_emplace(key);
  ++it->second.refCount;
  if (inserted) {
    requestDecode(key.request);
  } else if (it->second.state == EntryState::Parked) {
    it->second.state = EntryState::Loading;
    load(key, it->second);
  }
}

void SharedTextureCache::releaseEntry(const EntryKey& key) {
  const auto it = m_entries.find(key);
  if (it == m_entries.end()) {
    return;
  }
  if (--it->second.refCount > 0) {
    parkUnused(it->first, it->second);
    return;
  }
  unloadEntry(it->first, it->second);
  m_entries.erase(it);
  kLog.info("evicted {}", key.request.path);
  cancelDecodeIfUnused(key.request);
}

void SharedTextureCache::releaseLease(std::uint64_t id) {
  const auto it = m_leases.find(id);
  if (it == m_leases.end()) {
    return;
  }
  const EntryKey key = std::move(it->second.key);
  const std::optional<EntryKey> pending = std::move(it->second.pending);
  m_leases.erase(it);
  releaseEntry(key);
  if (pending.has_value()) {
    releaseEntry(*pending);
  }
}

void SharedTextureCache::parkLease(std::uint64_t id) {
  const auto it = m_leases.find(id);
  if (it == m_leases.end() || it->second.parking == Parking::Never) {
    return;
  }
  it->second.parking = Parking::Parked;
  if (const auto entry = m_entries.find(it->second.key); entry != m_entries.end()) {
    parkUnused(entry->first, entry->second);
  }
}

void SharedTextureCache::unparkLease(std::uint64_t id) {
  const auto it = m_leases.find(id);
  if (it == m_leases.end() || it->second.parking != Parking::Parked) {
    return;
  }
  it->second.parking = Parking::Allowed;
  const auto entry = m_entries.find(it->second.key);
  if (entry == m_entries.end()) {
    return;
  }
  switch (entry->second.state) {
  case EntryState::Loading:
  case EntryState::Ready:
    return;
  case EntryState::Parked:
  case EntryState::Failed:
    entry->second.state = EntryState::Loading;
    load(entry->first, entry->second);
    return;
  }
}

bool SharedTextureCache::hasActiveLease(const EntryKey& key) const {
  return std::ranges::any_of(m_leases, [&key](const auto& item) {
    const LeaseRecord& record = item.second;
    return (record.key == key && record.parking != Parking::Parked) || record.pending == key;
  });
}

bool SharedTextureCache::mayPark(const EntryKey& key) const {
  return std::ranges::any_of(m_leases, [&key](const auto& item) {
    const LeaseRecord& record = item.second;
    return record.parking != Parking::Never && (record.key == key || record.pending == key);
  });
}

void SharedTextureCache::parkUnused(const EntryKey& key, Entry& entry) {
  if (entry.state != EntryState::Ready || entry.saved == nullptr || hasActiveLease(key)) {
    return;
  }
  unloadEntry(key, entry);
  entry.state = EntryState::Parked;
  kLog.info("parked {}", key.request.path);
}

void SharedTextureCache::savePixels(DecodedImage image, std::uint64_t decode) {
  using Saved = std::shared_ptr<const SavedPixels>;
  auto shared = std::make_shared<DecodedImage>(std::move(image));
  BlockingPool::instance().run<Saved>(
      m_lifetimeToken, [shared] { return SavedPixels::write(std::move(*shared)); },
      [this, decode](const Saved& saved) {
        if (saved == nullptr) {
          return;
        }
        for (auto& [key, entry] : m_entries) {
          // An entry that lost this texture since is decoding again; that decode brings its own pixels.
          if (key.request == saved->image.request && entry.state == EntryState::Ready && entry.decode == decode) {
            entry.saved = saved;
            parkUnused(key, entry);
          }
        }
      }
  );
}

void SharedTextureCache::load(const EntryKey& key, Entry& entry) {
  if (entry.saved == nullptr) {
    requestDecode(key.request);
    return;
  }
  entry.readDeadline.start(kSavedReadLimit, [this, key] {
    const auto it = m_entries.find(key);
    if (it != m_entries.end() && it->second.state == EntryState::Loading && it->second.reading) {
      kLog.warn("the saved pixels of {} take too long", key.request.path);
      loadFromFile(it->first, it->second);
    }
  });
  if (std::exchange(entry.reading, true)) {
    return; // the read under way answers for this one too
  }
  using Read = std::optional<DecodedImage>;
  BlockingPool::instance().run<Read>(
      m_lifetimeToken, [saved = entry.saved] { return saved->read(); },
      [this, key, saved = entry.saved](const Read& image) {
        const auto it = m_entries.find(key);
        if (it == m_entries.end() || it->second.saved != saved) {
          return;
        }
        Entry& target = it->second;
        target.reading = false;
        target.readDeadline.stop();
        if (target.state != EntryState::Loading) {
          return;
        }
        if (!image) {
          kLog.warn("cannot read the saved pixels of {}", key.request.path);
          loadFromFile(it->first, target);
          return;
        }
        upload(it->first, target, *image);
        if (target.state == EntryState::Loading) {
          return; // no context now: reloadResidentTextures() asks again
        }
        target.fromFile = false;
        parkUnused(it->first, target);
        notifyLeases({key});
      }
  );
}

void SharedTextureCache::loadFromFile(const EntryKey& key, Entry& entry) {
  if (!std::exchange(entry.fromFile, true)) {
    requestDecode(key.request);
  }
}

const SharedTextureCache::Entry* SharedTextureCache::findLeaseEntry(std::uint64_t id) const {
  const auto lease = m_leases.find(id);
  if (lease == m_leases.end()) {
    return nullptr;
  }
  const auto entry = m_entries.find(lease->second.key);
  return entry != m_entries.end() ? &entry->second : nullptr;
}

void SharedTextureCache::setLeaseCoverage(std::uint64_t id, TextureCoverage coverage) {
  const auto it = m_leases.find(id);
  if (it == m_leases.end()) {
    return;
  }
  LeaseRecord& record = it->second;
  EntryKey target = record.key;
  target.request.coverage = effectiveCoverage(coverage);

  if (target == record.key) {
    if (record.pending.has_value()) {
      const EntryKey pending = *std::exchange(record.pending, std::nullopt);
      releaseEntry(pending);
    }
    return;
  }
  if (record.pending == target) {
    return;
  }

  retainEntry(target);
  if (record.pending.has_value()) {
    const EntryKey pending = *std::exchange(record.pending, std::nullopt);
    releaseEntry(pending);
  }

  const EntryState targetState = m_entries.find(target)->second.state;
  const auto active = m_entries.find(record.key);
  // A parked texture, or one on its way back from its saved pixels, is still what the lease shows.
  const bool activeReady = active != m_entries.end()
      && (active->second.state == EntryState::Ready || active->second.saved != nullptr);
  if (targetState == EntryState::Failed && activeReady) {
    releaseEntry(target);
    return;
  }
  if (targetState == EntryState::Loading && !activeReady) {
    // Nothing is shown either way, so retarget the lease now.
    const EntryKey previous = std::exchange(record.key, std::move(target));
    releaseEntry(previous);
    return;
  }
  record.pending = std::move(target);
  if (targetState != EntryState::Loading) {
    m_deferredSwitches.push_back(id);
    signalMain();
  }
}

bool SharedTextureCache::resolvePending(LeaseRecord& record) {
  const auto it = m_entries.find(*record.pending);
  if (it == m_entries.end()) {
    record.pending.reset();
    return false;
  }
  if (it->second.state == EntryState::Loading) {
    return false;
  }
  const EntryKey pending = *std::exchange(record.pending, std::nullopt);
  if (it->second.state == EntryState::Failed) {
    releaseEntry(pending);
    return false;
  }
  const EntryKey previous = std::exchange(record.key, pending);
  releaseEntry(previous);
  if (const auto current = m_entries.find(record.key); current != m_entries.end()) {
    parkUnused(current->first, current->second);
  }
  return true;
}

TextureCoverage SharedTextureCache::effectiveCoverage(TextureCoverage coverage) {
  // A crop drops no texel the renderer samples, so it holds with mipmaps off too.
  return coverage.empty() || (!coverage.centerCrop && !TextureManager::globalMipmapsEnabled()) ? TextureCoverage{}
                                                                                              : coverage;
}

void SharedTextureCache::requestDecode(const SharedTextureRequest& request) {
  if (!m_pendingDecodes.insert(request).second) {
    return;
  }
  {
    std::scoped_lock lock(m_queueMutex);
    m_jobQueue.push_back(request);
    // One worker: wallpapers decode to hundreds of MB each, and they are requested one at a time anyway.
    m_workers.spawn([this](std::size_t slot) { workerLoop(slot); });
  }
  m_queueCv.notify_one();
}

void SharedTextureCache::cancelDecodeIfUnused(const SharedTextureRequest& request) {
  if (!m_pendingDecodes.contains(request) || hasLoadingEntry(request)) {
    return;
  }
  // A decode already running finishes and its result is dropped in dispatch(); only queued work can be skipped.
  bool removed = false;
  {
    std::scoped_lock lock(m_queueMutex);
    if (const auto it = std::ranges::find(m_jobQueue, request); it != m_jobQueue.end()) {
      m_jobQueue.erase(it);
      removed = true;
    }
  }
  if (removed) {
    m_pendingDecodes.erase(request);
  }
}

bool SharedTextureCache::hasLoadingEntry(const SharedTextureRequest& request) const {
  return std::ranges::any_of(m_entries, [&request](const auto& item) {
    return item.first.request == request && item.second.state == EntryState::Loading
        && (item.second.saved == nullptr || item.second.fromFile);
  });
}

void SharedTextureCache::upload(const EntryKey& key, Entry& entry, const DecodedImage& image) {
  if (!makeCurrentFor(key)) {
    return;
  }
  TextureManager* manager = textureManagerFor(key);
  TextureHandle handle = key.request.kind == SharedTextureKind::AlphaMask
      ? manager->loadFromPixels(
            image.pixels.data(), image.width, image.height, TextureDataFormat::Alpha, TextureFilter::Linear, true
        )
      : manager->loadFromRgba(image.pixels.data(), image.width, image.height, true);
  if (!handle.valid()) {
    kLog.warn("failed to upload {} ({}x{})", key.request.path, image.width, image.height);
    entry.state = EntryState::Failed;
    return;
  }
  handle.sourceWidth = image.sourceWidth;
  handle.sourceHeight = image.sourceHeight;
  handle.opaque = image.opaque;
  entry.handle = handle;
  entry.luma = image.luma;
  entry.size = {.width = image.width, .height = image.height};
  entry.landscape = image.sourceWidth > image.sourceHeight;
  entry.state = EntryState::Ready;
  kLog.info(
      "uploaded {} ({}x{} from {}x{})", key.request.path, image.width, image.height, image.sourceWidth,
      image.sourceHeight
  );
}

void SharedTextureCache::unloadEntry(const EntryKey& key, Entry& entry) {
  if (entry.state != EntryState::Ready || !entry.handle.valid()) {
    return;
  }
  // If the context can't be bound (lost on resume), the GPU object is already gone.
  if (makeCurrentFor(key)) {
    textureManagerFor(key)->unload(entry.handle);
  }
  entry.handle = {};
}

TextureManager* SharedTextureCache::textureManagerFor(const EntryKey& key) const {
  return key.backend != nullptr ? &key.backend->textureManager() : m_textureManager.get();
}

bool SharedTextureCache::makeCurrentFor(const EntryKey& key) {
  if (key.backend != nullptr) {
    return key.backend->makeCurrentNoSurface();
  }
  if (m_sharedGl == nullptr) {
    return false;
  }
  // Backend contexts share the root context's share-list, so uploads/deletes work on whichever context is bound. If
  // a backend already owns the thread's context (mid-frame), switching away would drop its draw surface and break its
  // trailing eglSwapBuffers.
  if (eglGetCurrentContext() != EGL_NO_CONTEXT) {
    return true;
  }
  return m_sharedGl->makeCurrentSurfaceless();
}

void SharedTextureCache::workerLoop(std::size_t slot) {
  while (true) {
    // Every queued request for the same file shares one decode; each coverage gets its own reduction.
    std::vector<SharedTextureRequest> batch;
    {
      std::unique_lock lock(m_queueMutex);
      if (!m_queueCv.wait_for(lock, IdleWorkerSlots::kIdleExit, [this] {
            return m_shutdown.load() || !m_jobQueue.empty();
          })) {
        m_workers.exited(slot);
        return;
      }
      if (m_shutdown.load()) {
        return;
      }
      batch.push_back(std::move(m_jobQueue.front()));
      m_jobQueue.pop_front();
      for (auto it = m_jobQueue.begin(); it != m_jobQueue.end();) {
        if (it->path == batch.front().path && it->kind == batch.front().kind) {
          batch.push_back(std::move(*it));
          it = m_jobQueue.erase(it);
        } else {
          ++it;
        }
      }
    }

    // A copy: reduce() moves each request out of the batch before store() needs the path.
    const std::string path = batch.front().path;
    const bool alphaMask = batch.front().kind == SharedTextureKind::AlphaMask;
    const std::optional<FileIdentity> file = FileIdentity::of(path);
    const auto decodedFile = [&]() { return FileIdentity::of(path) == file ? file : std::nullopt; };
    const auto blur = [alphaMask](DecodedImage& image) {
      if (!alphaMask && !image.request.screen.empty()) {
        composeBlurredScreen(image.pixels, image.width, image.height, image.request.screen);
        image.opaque = true;
        image.luma = rgbaLumaGrid(image.pixels, image.width, image.height, true);
        return;
      }
      if (image.request.blur <= 0.0F) {
        if (!alphaMask) {
          image.luma = rgbaLumaGrid(image.pixels, image.width, image.height);
        }
        return;
      }
      // A blurred image keeps no fine detail, so a small copy looks the same and blurs many times faster.
      while (std::max(image.width, image.height) > kBlurredMaxSide) {
        halveInPlace(image.pixels, image.width, image.height, 4);
      }
      const float radius = image.request.blur * static_cast<float>(std::max(image.width, image.height));
      blurRgba(image.pixels, image.width, image.height, static_cast<int>(std::lround(radius)));
      if (!alphaMask) {
        image.luma = rgbaLumaGrid(image.pixels, image.width, image.height);
      }
    };

    if (!alphaMask) {
      std::vector<DecodedImage> cached;
      for (const SharedTextureRequest& request : batch) {
        // A blurred request is never cropped, so it must not read the cropped file of the same coverage.
        const bool croppedFile = request.coverage.centerCrop && request.blur > 0.0F;
        const auto file = croppedFile ? std::nullopt : pixel_cache::fileFor(path, request.coverage);
        DecodedImage image{.request = request};
        pixel_cache::Header header;
        if (!file || !pixel_cache::read(*file, header, image.pixels)) {
          break;
        }
        image.width = header.width;
        image.height = header.height;
        image.sourceWidth = header.sourceWidth;
        image.sourceHeight = header.sourceHeight;
        image.opaque = header.opaque != 0;
        cached.push_back(std::move(image));
      }
      if (cached.size() == batch.size()) {
        const auto from = decodedFile();
        for (DecodedImage& image : cached) {
          image.file = from;
          blur(image);
          pushResult(std::move(image));
        }
        continue;
      }
    }

    auto loaded = loadImageFile(path);
    if (!loaded) {
      kLog.warn("failed to decode {} ({})", ImageSourceLog::describe(path), loaded.error());
      for (SharedTextureRequest& request : batch) {
        pushResult(DecodedImage{.request = std::move(request), .failed = true});
      }
      continue;
    }

    const auto from = decodedFile();
    const int sourceWidth = loaded->width;
    const int sourceHeight = loaded->height;
    if (alphaMask) {
      packFirstChannel(loaded->rgba, sourceWidth, sourceHeight);
    }
    // Averaging fully opaque pixels stays fully opaque, so the source answer holds for every reduction.
    const bool opaque = !alphaMask && allOpaque(loaded->rgba);

    // Smallest reduction first, so each result is copied out before the buffer is halved further.
    std::ranges::sort(batch, {}, [sourceWidth, sourceHeight](const SharedTextureRequest& request) {
      return reductionLevel(sourceWidth, sourceHeight, request.coverage);
    });
    std::vector<std::uint8_t> pixels = std::move(loaded->rgba);
    int width = sourceWidth;
    int height = sourceHeight;
    int level = 0;
    const auto reduce = [&](SharedTextureRequest& request) {
      const int target = reductionLevel(sourceWidth, sourceHeight, request.coverage);
      for (; level < target; ++level) {
        halveInPlace(pixels, width, height, alphaMask ? 1 : 4);
      }
      return DecodedImage{
          .request = std::move(request),
          .width = width,
          .height = height,
          .sourceWidth = sourceWidth,
          .sourceHeight = sourceHeight,
          .opaque = opaque,
          .file = from,
      };
    };
    // Copies the centered region of the full-size buffer. The kept size has the source's parity, so the crop starts
    // on a whole pixel and the shader's center mapping samples the same texels as with the full image.
    const auto crop = [&](DecodedImage& image) {
      const TextureCoverage coverage = image.request.coverage;
      if (!coverage.centerCrop || image.request.blur > 0.0F || level != 0) {
        return false;
      }
      const auto kept = [](int source, int wanted) {
        const int size = std::min(source, wanted);
        return size + (source - size) % 2;
      };
      const int cropWidth = kept(width, coverage.width);
      const int cropHeight = kept(height, coverage.height);
      const std::size_t bytes = alphaMask ? 1U : 4U;
      const std::size_t rowBytes = static_cast<std::size_t>(cropWidth) * bytes;
      image.pixels.resize(rowBytes * static_cast<std::size_t>(cropHeight));
      for (int y = 0; y < cropHeight; ++y) {
        const std::size_t sourceRow = static_cast<std::size_t>(y + (height - cropHeight) / 2);
        const std::size_t from =
            (sourceRow * static_cast<std::size_t>(width) + static_cast<std::size_t>((width - cropWidth) / 2)) * bytes;
        std::copy_n(pixels.begin() + static_cast<std::ptrdiff_t>(from), rowBytes,
                    image.pixels.begin() + static_cast<std::ptrdiff_t>(rowBytes * static_cast<std::size_t>(y)));
      }
      image.width = cropWidth;
      image.height = cropHeight;
      return true;
    };
    // Only a reduced or cropped image: a full-size copy would cost as much disk as it saves decode time. Runs after
    // the result is pushed, so a cache miss does not wait for the disk write.
    const auto store = [&](TextureCoverage coverage, int storedWidth, int storedHeight,
                           const std::vector<std::uint8_t>& stored) {
      if (alphaMask) {
        return;
      }
      if (const auto file = pixel_cache::fileFor(path, coverage)) {
        pixel_cache::write(
            *file,
            {.width = storedWidth,
             .height = storedHeight,
             .sourceWidth = sourceWidth,
             .sourceHeight = sourceHeight,
             .opaque = opaque ? 1U : 0U},
            stored
        );
      }
    };
    const auto publish = [&](DecodedImage image, bool last) {
      const TextureCoverage coverage = image.request.coverage;
      std::optional<std::vector<std::uint8_t>> cropped;
      if (crop(image)) {
        if (!alphaMask) {
          cropped = image.pixels;
        }
      } else if (last && (alphaMask || level == 0)) {
        image.pixels = std::move(pixels);
      } else {
        image.pixels = pixels;
      }
      const int storedWidth = image.width;
      const int storedHeight = image.height;
      blur(image);
      pushResult(std::move(image));
      if (cropped) {
        store(coverage, storedWidth, storedHeight, *cropped);
      } else if (level > 0) {
        store(coverage, width, height, pixels);
      }
    };
    for (std::size_t i = 0; i + 1 < batch.size(); ++i) {
      publish(reduce(batch[i]), false);
    }
    publish(reduce(batch.back()), true);
  }
}

void SharedTextureCache::pushResult(DecodedImage image) {
  {
    std::scoped_lock lock(m_resultMutex);
    m_results.push_back(std::move(image));
  }
  signalMain();
}

void SharedTextureCache::signalMain() {
  if (!m_wake.valid()) {
    return;
  }
  if (!m_wake.signal()) {
    kLog.warn("failed to signal texture cache wake: errno={}", errno);
  }
}

std::size_t SharedTextureCache::RequestHash::operator()(const SharedTextureRequest& request) const noexcept {
  return std::hash<std::string>{}(request.path) ^ (static_cast<std::size_t>(request.kind) << 1U);
}

std::size_t SharedTextureCache::EntryKeyHash::operator()(const EntryKey& key) const noexcept {
  return RequestHash{}(key.request) ^ (std::hash<const void*>{}(key.backend) << 2U);
}
