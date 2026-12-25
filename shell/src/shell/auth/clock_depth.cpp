#include "shell/auth/clock_depth.h"

#include "core/blocking_pool.h"
#include "core/log.h"
#include "render/core/image_file_loader.h"
#include "shell/wallpaper/wallpaper_depth.h"

#include <array>
#include <cstring>
#include <fstream>
#include <system_error>
#include <utility>

namespace {
  constexpr Logger kLog("clock-depth");

  // The mask file is the wallpaper's own size: its header says that size without decoding it.
  std::optional<std::pair<int, int>> pngSize(const std::filesystem::path& file) {
    std::array<unsigned char, 24> head{};
    std::ifstream in(file, std::ios::binary);
    if (!in.read(reinterpret_cast<char*>(head.data()), head.size()) || std::memcmp(head.data() + 12, "IHDR", 4) != 0) {
      return std::nullopt;
    }
    const auto number = [&head](std::size_t at) {
      return static_cast<int>(
          (std::uint32_t{head[at]} << 24U)
          | (std::uint32_t{head[at + 1]} << 16U)
          | (std::uint32_t{head[at + 2]} << 8U)
          | std::uint32_t{head[at + 3]}
      );
    };
    return std::pair{number(16), number(20)};
  }

  std::optional<DepthMask> readMask(const std::filesystem::path& file) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) {
      return std::nullopt;
    }
    const auto source = pngSize(file);
    auto picture = loadImageFile(WallpaperDepth::pictureFileFor(file).string());
    if (!source || !picture) {
      kLog.warn("cannot read the mask {}: {}", file.string(), source ? picture.error() : "not a PNG");
      return std::nullopt;
    }
    return DepthMask{
        .pixels = std::move(picture->rgba),
        .width = picture->width,
        .height = picture->height,
        .sourceWidth = source->first,
        .sourceHeight = source->second,
    };
  }
} // namespace

struct ClockDepth::Loaded {
  bool found = false;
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
      [dir = m_cacheDir, key = *m_key] {
        Loaded loaded;
        const auto file = WallpaperDepth::maskFileFor(dir, key.backdrop.wallpaper);
        if (!file) {
          return loaded;
        }
        // The picture is read for this cut alone and dropped with it.
        if (const auto mask = readMask(*file)) {
          loaded.found = true;
          loaded.cut = cropDepthFront(*mask, key.backdrop.view, key.box);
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
  m_missing = !loaded.found;
  if (m_cut == loaded.cut) {
    return;
  }
  m_cut = std::move(loaded.cut);
  if (m_ready) {
    m_ready();
  }
}
