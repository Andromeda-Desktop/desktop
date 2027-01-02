#include "shell/auth/clock_depth.h"

#include "core/blocking_pool.h"
#include "core/files/wallpaper_library.h"
#include "core/log.h"
#include "render/core/image_file_loader.h"
#include "render/core/texture_manager.h"
#include "render/live/live_art.h"
#include "wallpaper/wallpaper_depth.h"

#include <array>
#include <cstring>
#include <format>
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

} // namespace

std::optional<DepthMask> readDepthMask(const std::filesystem::path& file) {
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

std::optional<DepthMask> liveDepthMask(const std::string& wallpaper, int width) {
  auto depth = live::readDepth(wallpaper, width);
  if (!depth) {
    return std::nullopt;
  }
  return DepthMask{
      .pixels = std::move(depth->picture.rgba),
      .width = depth->picture.width,
      .height = depth->picture.height,
      .sourceWidth = depth->stillWidth,
      .sourceHeight = depth->stillHeight,
      .exact = true,
      .sway = depth->sway,
  };
}

// One wallpaper over one screen, with what stands in front of it: found once for every clock there.
class ClockDepth::Sheet {
public:
  Sheet(std::filesystem::path maskDir, std::string wallpaper, DepthView view, float scale)
      : m_maskDir(std::move(maskDir)), m_wallpaper(std::move(wallpaper)), m_view(view), m_scale(scale) {}

  [[nodiscard]] static std::shared_ptr<Sheet> of(const std::filesystem::path& maskDir, const ClockBackdrop& backdrop) {
    // UI thread only; a sheet lives as long as a clock over it.
    static std::vector<std::weak_ptr<Sheet>> sheets;
    std::erase_if(sheets, [](const std::weak_ptr<Sheet>& sheet) { return sheet.expired(); });
    for (const std::weak_ptr<Sheet>& known : sheets) {
      if (auto sheet = known.lock(); sheet != nullptr
          && sheet->m_maskDir == maskDir
          && sheet->shows(backdrop)) {
        return sheet;
      }
    }
    auto sheet = std::make_shared<Sheet>(maskDir, backdrop.wallpaper, backdrop.view, backdrop.pixelScale);
    sheets.push_back(sheet);
    sheet->load();
    return sheet;
  }

  [[nodiscard]] bool shows(const ClockBackdrop& backdrop) const {
    return m_wallpaper == backdrop.wallpaper && m_view == backdrop.view && m_scale == backdrop.pixelScale;
  }

  struct Found {
    // Where the mask is, or will be; empty for a wallpaper with none to come.
    std::filesystem::path maskFile;
    // Of the mask the screen was cut from; empty: there is none.
    std::string stamp;
    DepthScreen screen;
  };
  // Null until the first look at the disk ends.
  [[nodiscard]] const Found* found() const noexcept { return m_found ? &*m_found : nullptr; }
  // Counts the changes of found().
  [[nodiscard]] std::uint64_t version() const noexcept { return m_version; }
  [[nodiscard]] Signal<>& changed() noexcept { return m_changed; }

  // found() as an alpha texture, made for the first who asks; null when nothing stands in front.
  [[nodiscard]] std::shared_ptr<const TextureHandle> texture(TextureManager& textures) {
    if (!m_found || m_found->screen.front.empty()) {
      return nullptr;
    }
    if (auto made = m_texture.lock();
        made != nullptr && m_textureVersion == m_version && made->generation == textures.generation()) {
      return made;
    }
    const DepthScreen& screen = m_found->screen;
    const TextureHandle handle =
        textures.loadFromPixels(screen.front.data(), screen.width, screen.height, TextureDataFormat::Alpha);
    if (!handle.valid()) {
      return nullptr;
    }
    const std::shared_ptr<const TextureHandle> made(new TextureHandle(handle), [&textures](const TextureHandle* gone) {
      TextureHandle unloaded = *gone;
      textures.unload(unloaded);
      delete gone;
    });
    m_texture = made;
    m_textureVersion = m_version;
    return made;
  }

  // Looks at the disk again, and reads a mask that is not the one shown.
  void load() {
    if (m_loading) {
      m_again = true;
      return;
    }
    m_loading = true;
    BlockingPool::instance().run<std::optional<Found>>(
        m_wallpaper, m_alive,
        [dir = m_maskDir, wallpaper = m_wallpaper, view = m_view, scale = m_scale,
         shown = m_found ? std::optional(m_found->stamp) : std::nullopt] { return read(dir, wallpaper, view, scale, shown); },
        [this](std::optional<Found> found) {
          m_loading = false;
          if (std::exchange(m_again, false)) {
            load();
          }
          if (found) {
            m_found = std::move(found);
            ++m_version;
            m_changed.emit();
          }
        }
    );
  }

private:
  // Nullopt: what is there is `shown`.
  [[nodiscard]] static std::optional<Found> read(
      const std::filesystem::path& maskDir, const std::string& wallpaper, const DepthView& view, float scale,
      const std::optional<std::string>& shown
  ) {
    Found found;
    std::optional<DepthMask> mask;
    if (wallpaper_library::isArt(wallpaper)) {
      found.stamp = "live";
      if (shown == found.stamp) {
        return std::nullopt;
      }
      mask = liveDepthMask(wallpaper, 1600);
    } else if (const auto file = WallpaperDepth::maskFileFor(maskDir, wallpaper)) {
      found.maskFile = *file;
      std::error_code ec;
      if (const auto made = std::filesystem::last_write_time(*file, ec); !ec) {
        found.stamp = std::format("{} {}", file->string(), made.time_since_epoch().count());
      }
      if (shown == found.stamp) {
        return std::nullopt;
      }
      mask = found.stamp.empty() ? std::nullopt : readDepthMask(*file);
    }
    if (!mask) {
      found.stamp.clear();
      return shown == found.stamp ? std::nullopt : std::optional(std::move(found));
    }
    found.screen = depthScreen(*mask, view, scale);
    return found;
  }

  const std::filesystem::path m_maskDir;
  const std::string m_wallpaper;
  const DepthView m_view;
  const float m_scale;
  std::optional<Found> m_found;
  std::uint64_t m_version = 0;
  std::weak_ptr<const TextureHandle> m_texture;
  std::uint64_t m_textureVersion = 0;
  bool m_loading = false;
  bool m_again = false;
  Signal<> m_changed;
  std::shared_ptr<void> m_alive = std::make_shared<char>();
};

ClockDepth::ClockDepth(std::filesystem::path cacheDir) : m_cacheDir(std::move(cacheDir)) {}

ClockDepth::~ClockDepth() { stopAwaiting(); }

void ClockDepth::setFileWatcher(FileWatcher* files) {
  stopAwaiting();
  m_files = files;
}

void ClockDepth::take(std::shared_ptr<Sheet> sheet) {
  stopAwaiting();
  m_sheetChanged = {};
  m_sheet = std::move(sheet);
  m_cut.reset();
  if (m_sheet == nullptr) {
    return;
  }
  m_sheetChanged = m_sheet->changed().connect([this] { onSheet(); });
  if (m_sheet->found() != nullptr) {
    awaitMask();
  }
}

void ClockDepth::onSheet() {
  awaitMask();
  if (m_ready) {
    m_ready();
  }
}

void ClockDepth::standOver(const ClockBackdrop& backdrop) {
  if (backdrop.wallpaper.empty()) {
    if (m_sheet != nullptr) {
      take(nullptr);
    }
  } else if (m_sheet == nullptr || !m_sheet->shows(backdrop)) {
    take(Sheet::of(m_cacheDir, backdrop));
  }
}

std::shared_ptr<const TextureHandle>
ClockDepth::screenFront(TextureManager& textures, const ClockBackdrop& backdrop, DepthBox box) {
  standOver(backdrop);
  const Sheet::Found* found = m_sheet != nullptr ? m_sheet->found() : nullptr;
  if (found == nullptr) {
    return nullptr;
  }
  box.x += backdrop.originX;
  box.y += backdrop.originY;
  if (!m_cut || m_cut->box != box || m_cut->version != m_sheet->version()) {
    m_cut = Cut{.box = box, .version = m_sheet->version(), .front = {}, .hidden = found->screen.hidden(box)};
  }
  return m_sheet->texture(textures);
}

std::optional<std::vector<std::uint8_t>>
ClockDepth::front(const ClockBackdrop& backdrop, const GlassCoverage& coverage) {
  if (backdrop.wallpaper.empty()) {
    standOver(backdrop);
    return std::vector<std::uint8_t>{};
  }
  // No glass for now (the password card): what was found stays for when it returns.
  if (coverage.alpha.empty()) {
    return std::vector<std::uint8_t>{};
  }
  standOver(backdrop);
  const Sheet::Found* found = m_sheet->found();
  if (found == nullptr) {
    return std::nullopt;
  }
  DepthBox box = depthBox(coverage);
  box.x += backdrop.originX;
  box.y += backdrop.originY;
  if (!m_cut || m_cut->box != box || m_cut->version != m_sheet->version()) {
    m_cut = Cut{.box = box, .version = m_sheet->version(), .front = found->screen.crop(box)};
  }
  m_cut->hidden = hiddenShare(coverage, m_cut->front);
  return m_cut->front;
}

ClockDepth::Answer ClockDepth::answer() const {
  constexpr float kCrowded = 0.45F;
  const Sheet::Found* found = m_sheet != nullptr ? m_sheet->found() : nullptr;
  if (found == nullptr || found->stamp.empty() || !m_cut) {
    return Answer::Nothing;
  }
  if (found->screen.front.empty()) {
    return Answer::Flat;
  }
  if (m_cut->hidden <= 0.0F) {
    return Answer::Beside;
  }
  return m_cut->hidden > kCrowded ? Answer::Crowded : Answer::Shown;
}

void ClockDepth::forget() {
  if (m_sheet != nullptr) {
    m_sheet->load();
  }
}

void ClockDepth::awaitMask() {
  const Sheet::Found* found = m_sheet->found();
  const bool waits = found != nullptr && found->stamp.empty() && !found->maskFile.empty();
  if (!waits) {
    stopAwaiting();
    return;
  }
  if (m_files == nullptr || m_watch) {
    return;
  }
  const std::filesystem::path maskFile = found->maskFile;
  const auto id = m_files->watch(maskFile, [this] { forget(); }, FileWatcher::WatchTrigger::WriteCompleted);
  if (id < 0) {
    return;
  }
  m_watch = id;
  // Written between the read and the watch: look again now.
  std::error_code ec;
  if (std::filesystem::is_regular_file(maskFile, ec)) {
    forget();
  }
}

void ClockDepth::stopAwaiting() {
  if (m_watch) {
    m_files->unwatch(*std::exchange(m_watch, std::nullopt));
  }
}

std::string_view depthNoteFor(std::optional<WallpaperDepth::Status> status, ClockDepth::Answer answer) {
  if (!status) {
    return "desktop-widgets.style.depth-notes.missing";
  }
  switch (*status) {
  case WallpaperDepth::Status::Making:
    return "desktop-widgets.style.depth-notes.making";
  case WallpaperDepth::Status::NotAllowed:
    return "desktop-widgets.style.depth-notes.memory";
  case WallpaperDepth::Status::Moving:
    return "desktop-widgets.style.depth-notes.still";
  case WallpaperDepth::Status::Unreadable:
    return "desktop-widgets.style.depth-notes.unreadable";
  case WallpaperDepth::Status::Ready:
    break;
  }
  switch (answer) {
  case ClockDepth::Answer::Flat:
    return "desktop-widgets.style.depth-notes.flat";
  case ClockDepth::Answer::Beside:
    return "desktop-widgets.style.depth-notes.beside";
  case ClockDepth::Answer::Crowded:
    return "desktop-widgets.style.depth-notes.crowded";
  case ClockDepth::Answer::Nothing:
  case ClockDepth::Answer::Shown:
    break;
  }
  return {};
}
