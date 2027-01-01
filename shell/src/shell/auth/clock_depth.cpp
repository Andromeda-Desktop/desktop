#include "shell/auth/clock_depth.h"

#include "core/blocking_pool.h"
#include "core/files/wallpaper_library.h"
#include "core/log.h"
#include "render/core/image_file_loader.h"
#include "render/live/live_art.h"
#include "wallpaper/wallpaper_depth.h"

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

  bool nothingInFront(const DepthMask& mask) {
    constexpr std::uint8_t kSome = 128;
    for (std::size_t at = 3; at < mask.pixels.size(); at += 4) {
      if (mask.pixels[at] >= kSome) {
        return false;
      }
    }
    return true;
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

struct ClockDepth::Loaded {
  // Where the mask is, or will be; empty for a wallpaper with none to come.
  std::filesystem::path maskFile;
  bool there = false;
  bool found = false;
  bool flat = false;
  std::vector<std::uint8_t> cut;
  // Set when this load judged the cut.
  std::optional<bool> readable;
  bool crowded = false;
};

namespace {
  // The share of `words` that stands behind `front`.
  float hiddenShare(const GlassCoverage& words, std::span<const std::uint8_t> front) {
    if (words.alpha.size() != front.size()) {
      return 0.0F;
    }
    std::uint64_t all = 0;
    std::uint64_t hidden = 0;
    for (std::size_t i = 0; i < front.size(); ++i) {
      all += words.alpha[i];
      hidden += static_cast<std::uint64_t>(words.alpha[i]) * front[i] / 255U;
    }
    return all > 0 ? static_cast<float>(hidden) / static_cast<float>(all) : 0.0F;
  }
  constexpr float kCrowded = 0.45F;
} // namespace

ClockDepth::ClockDepth(std::filesystem::path cacheDir) : m_cacheDir(std::move(cacheDir)) {}

ClockDepth::~ClockDepth() { stopAwaiting(); }

void ClockDepth::setFileWatcher(FileWatcher* files) {
  stopAwaiting();
  m_files = files;
}

std::optional<std::vector<std::uint8_t>>
ClockDepth::front(const ClockBackdrop& backdrop, const GlassCoverage& coverage, const ClockFaces& faces) {
  if (backdrop.wallpaper.empty()) {
    if (m_key.has_value()) {
      ++m_generation;
      stopAwaiting();
      m_key.reset();
      m_cut.reset();
      m_found = false;
    }
    return std::vector<std::uint8_t>{};
  }
  // No glass for now (the password card): the cut stays for when it returns, so it comes back with the digits.
  if (coverage.alpha.empty()) {
    return std::vector<std::uint8_t>{};
  }
  DepthBox box = depthBox(coverage);
  box.x += backdrop.originX;
  box.y += backdrop.originY;
  const Key key{.backdrop = backdrop, .box = box, .place = faces.place};
  if (m_key != key) {
    stopAwaiting();
    m_key = key;
    m_cut.reset();
    load(faces);
  } else if (m_stale) {
    load(faces);
  }
  if (!m_cut.has_value()) {
    return std::nullopt;
  }
  if (m_cut->empty() || !judged() || !m_verdict->readable) {
    return std::vector<std::uint8_t>{};
  }
  return *m_cut;
}

ClockDepth::Answer ClockDepth::answer() const {
  if (!m_cut || !m_found) {
    return Answer::Nothing;
  }
  if (m_cut->empty()) {
    return m_flat ? Answer::Flat : Answer::Beside;
  }
  if (!judged() || !m_verdict->readable) {
    return Answer::Hides;
  }
  return m_verdict->crowded ? Answer::Crowded : Answer::Shown;
}

bool ClockDepth::judged() const {
  return m_verdict && m_verdict->backdrop == m_key->backdrop && m_verdict->place == m_key->place;
}

void ClockDepth::load(const ClockFaces& faces) {
  // A mask that may have changed is judged again.
  const bool judge = m_stale || !judged();
  m_stale = false;
  BlockingPool::instance().run<Loaded>(
      m_key->backdrop.wallpaper, m_alive,
      [dir = m_cacheDir, key = *m_key, judge, words = faces.words, every = judge ? faces.draw() : ClockFacesJob{}] {
        Loaded loaded;
        std::optional<DepthMask> mask;
        if (wallpaper_library::isArt(key.backdrop.wallpaper)) {
          mask = liveDepthMask(key.backdrop.wallpaper, 1600);
        } else if (const auto file = WallpaperDepth::maskFileFor(dir, key.backdrop.wallpaper)) {
          loaded.maskFile = *file;
          std::error_code ec;
          loaded.there = std::filesystem::is_regular_file(*file, ec);
          mask = readDepthMask(*file);
        }
        // The picture is read for this cut alone and dropped with it.
        if (mask) {
          loaded.found = true;
          loaded.flat = nothingInFront(*mask);
          loaded.cut = cropDepthFront(*mask, key.backdrop.view, key.box);
          if (judge && !loaded.cut.empty()) {
            const std::vector<GlassCoverage> shown = every();
            loaded.readable = words || depthReadable(*mask, key.backdrop.view, key.box, shown, loaded.cut);
            loaded.crowded = words && !shown.empty() && hiddenShare(shown.front(), loaded.cut) > kCrowded;
          }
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
  stopAwaiting();
  m_found = loaded.found;
  m_flat = loaded.flat;
  if (!loaded.found && !loaded.maskFile.empty()) {
    awaitMask(loaded.maskFile);
    // Written between the read and the watch: look again now.
    std::error_code ec;
    if (m_watch && !loaded.there && std::filesystem::is_regular_file(loaded.maskFile, ec)) {
      m_stale = true;
    }
  }
  if (loaded.readable) {
    m_verdict = Verdict{.backdrop = m_key->backdrop, .place = m_key->place, .readable = *loaded.readable, .crowded = loaded.crowded};
  } else if (m_cut == loaded.cut && !m_stale) {
    return;
  }
  m_cut = std::move(loaded.cut);
  if (m_ready) {
    m_ready();
  }
}

void ClockDepth::awaitMask(const std::filesystem::path& maskFile) {
  if (m_files == nullptr) {
    return;
  }
  const auto id = m_files->watch(
      maskFile,
      [this] {
        m_stale = true;
        if (m_ready) {
          m_ready();
        }
      },
      FileWatcher::WatchTrigger::WriteCompleted
  );
  if (id >= 0) {
    m_watch = id;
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
  case ClockDepth::Answer::Hides:
    return "desktop-widgets.style.depth-notes.hides";
  case ClockDepth::Answer::Nothing:
  case ClockDepth::Answer::Shown:
    break;
  }
  return {};
}
