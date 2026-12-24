#include "shell/auth/clock_depth.h"

#include "core/blocking_pool.h"
#include "core/log.h"
#include "render/core/image_file_loader.h"
#include "shell/wallpaper/wallpaper_depth.h"

#include <system_error>
#include <utility>

namespace {
  constexpr Logger kLog("clock-depth");
  // As large as WallpaperDepth makes them; a larger cached mask is scaled down.
  constexpr int kMaskLongSide = 1920;

  std::shared_ptr<const DepthMask> readMask(const std::filesystem::path& file) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) {
      return nullptr;
    }
    const auto image = loadImageFile(file.string(), kMaskLongSide);
    if (!image) {
      kLog.warn("cannot read the mask {}: {}", file.string(), image.error());
      return nullptr;
    }
    auto mask = std::make_shared<DepthMask>();
    mask->width = image->width;
    mask->height = image->height;
    mask->sourceWidth = image->sourceWidth;
    mask->sourceHeight = image->sourceHeight;
    mask->pixels.resize(static_cast<std::size_t>(image->width) * static_cast<std::size_t>(image->height));
    for (std::size_t i = 0; i < mask->pixels.size(); ++i) {
      mask->pixels[i] = image->rgba[i * 4];
    }
    return mask;
  }
} // namespace

struct ClockDepth::Loaded {
  std::filesystem::path file;
  std::shared_ptr<const DepthMask> mask;
  std::vector<std::uint8_t> cut;
};

ClockDepth::ClockDepth(std::filesystem::path cacheDir) : m_cacheDir(std::move(cacheDir)) {}

std::optional<std::vector<std::uint8_t>>
ClockDepth::front(const ClockBackdrop& backdrop, const GlassCoverage& coverage, bool look) {
  if (backdrop.wallpaper.empty()) {
    if (m_key.has_value()) {
      ++m_generation;
      m_key.reset();
      m_cut.reset();
      m_loading = false;
    }
    return std::vector<std::uint8_t>{};
  }
  // No glass for now (the password card): the cut stays for when it returns, so it comes back with the digits.
  if (coverage.alpha.empty()) {
    return std::vector<std::uint8_t>{};
  }
  const Key key{.backdrop = backdrop, .box = depthBox(coverage)};
  if (m_key != key) {
    m_key = key;
    m_cut.reset();
    load();
  } else if (m_stale || (look && m_missing && !m_loading)) {
    load();
  }
  if (!m_cut.has_value()) {
    return std::nullopt;
  }
  if (m_cut->empty() || !depthFrontReadable(coverage, *m_cut)) {
    return std::vector<std::uint8_t>{};
  }
  return *m_cut;
}

void ClockDepth::load() {
  m_loading = true;
  m_stale = false;
  BlockingPool::instance().run<Loaded>(
      m_alive,
      [dir = m_cacheDir, key = *m_key, held = m_mask, heldFile = m_maskFile] {
        Loaded loaded;
        const auto file = WallpaperDepth::maskFileFor(dir, key.backdrop.wallpaper);
        if (!file) {
          return loaded;
        }
        loaded.file = *file;
        loaded.mask = *file == heldFile && held != nullptr ? held : readMask(*file);
        if (loaded.mask != nullptr) {
          loaded.cut = cropDepthFront(*loaded.mask, key.backdrop.view, key.box);
        }
        return loaded;
      },
      [this, generation = ++m_generation](Loaded loaded) { onLoaded(generation, std::move(loaded)); }
  );
}

void ClockDepth::onLoaded(std::uint64_t generation, Loaded loaded) {
  // A later load, or none wanted any more.
  if (generation != m_generation) {
    return;
  }
  m_loading = false;
  m_missing = loaded.mask == nullptr;
  m_mask = std::move(loaded.mask);
  m_maskFile = std::move(loaded.file);
  if (m_cut == loaded.cut) {
    return;
  }
  m_cut = std::move(loaded.cut);
  if (m_ready) {
    m_ready();
  }
}
