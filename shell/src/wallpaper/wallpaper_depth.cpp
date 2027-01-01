#include "wallpaper/wallpaper_depth.h"

#include "core/blocking_pool.h"
#include "core/files/directory_scanner.h"
#include "core/files/wallpaper_library.h"
#include "core/log.h"
#include "protocols/async_file_writer.h"
#include "protocols/xdg_dirs.h"
#include "render/core/image_decoder.h"
#include "render/core/image_file_loader.h"
#include "util/file_utils.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <format>
#include <ranges>
#include <stb/stb_image_resize2.h>
#include <stb/stb_image_write.h>
#include <string_view>
#include <sys/stat.h>
#include <system_error>
#include <utility>

namespace {

  constexpr Logger kLog("wallpaper-depth");

  constexpr int kMaskVersion = 3;
  constexpr int kLongSide = 1920;
  constexpr int kMinSide = 32; // the helper refuses smaller pictures
  constexpr std::chrono::seconds kTimeout{30};
  constexpr std::string_view kPrefix = "wallpaper-depth-";
  constexpr std::string_view kSuffix = ".png";
  constexpr std::string_view kPictureSuffix = ".picture.png";
  constexpr std::size_t kHashDigits = 16;
  constexpr std::size_t kMaxGifProbeBytes = std::size_t{512} * 1024 * 1024;

  // Names the version of the file on disk; empty when it cannot be read.
  std::string fileKey(const std::string& path) {
    struct stat info{};
    if (::stat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode)) {
      return {};
    }
    const std::string identity = std::format(
        "{}{}{}.{}:{}:{}", path, '\0', info.st_mtim.tv_sec, info.st_mtim.tv_nsec, info.st_size, kMaskVersion
    );
    std::uint64_t hash = 0xcbf29ce484222325ULL;
    for (const char byte : identity) {
      hash = (hash ^ static_cast<unsigned char>(byte)) * 0x100000001b3ULL;
    }
    return std::format("{:016x}", hash);
  }

  std::filesystem::path maskFile(const std::filesystem::path& dir, const std::string& key) {
    return dir / std::format("{}{}{}", kPrefix, key, kSuffix);
  }

  bool isOwnName(std::string_view name, std::string_view suffix) {
    if (name.size() != kPrefix.size() + kHashDigits + suffix.size()
        || !name.starts_with(kPrefix)
        || !name.ends_with(suffix)) {
      return false;
    }
    return std::ranges::all_of(name.substr(kPrefix.size(), kHashDigits), [](char c) {
      return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
  }

  void prune(const std::filesystem::path& dir, const std::filesystem::path& newest) {
    std::error_code ec;
    std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> masks;
    std::vector<std::filesystem::path> pictures;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
      const std::string name = it->path().filename().string();
      std::error_code fileError;
      if (isOwnName(name, kPictureSuffix)) {
        pictures.push_back(it->path());
      } else if (isOwnName(name, kSuffix) && it->path() != newest) {
        const auto used = it->last_write_time(fileError);
        if (!fileError) {
          masks.emplace_back(used, it->path());
        }
      }
    }
    // A picture without its mask: the shell ended between the two writes.
    for (const auto& picture : pictures) {
      const std::string name = picture.filename().string();
      if (!std::filesystem::exists(maskFile(dir, name.substr(kPrefix.size(), kHashDigits)), ec)) {
        std::filesystem::remove(picture, ec);
      }
    }
    std::ranges::sort(masks, std::greater{});
    for (const auto& [used, path] : masks | std::views::drop(WallpaperDepth::kCachedMasks - 1)) {
      std::filesystem::remove(path, ec);
      std::filesystem::remove(WallpaperDepth::pictureFileFor(path), ec);
    }
  }

  bool isAnimated(const std::vector<std::uint8_t>& data) {
    const std::string_view bytes(reinterpret_cast<const char*>(data.data()), data.size());
    if (bytes.starts_with("GIF8")) {
      const auto gif = decodeAnimatedGif(data.data(), data.size(), 2, kMaxGifProbeBytes);
      return gif && gif->frames.size() > 1;
    }
    if (bytes.size() > 20 && bytes.starts_with("RIFF") && bytes.substr(8, 8) == "WEBPVP8X") {
      return (data[20] & 0x02U) != 0;
    }
    if (bytes.starts_with("\x89PNG\r\n\x1a\n")) {
      // An animated PNG announces itself with acTL before the first image data.
      for (std::size_t at = 8; at + 8 <= bytes.size();) {
        const std::string_view type = bytes.substr(at + 4, 4);
        if (type == "acTL") {
          return true;
        }
        if (type == "IDAT") {
          break;
        }
        std::size_t length = 0;
        for (std::size_t i = 0; i < 4; ++i) {
          length = (length << 8U) | data[at + i];
        }
        at += 12 + length;
      }
    }
    return false;
  }

  void appendPng(void* context, void* data, int size) {
    auto& out = *static_cast<std::string*>(context);
    out.append(static_cast<const char*>(data), static_cast<std::size_t>(size));
  }

} // namespace

struct WallpaperDepth::Lookup {
  std::string key;
  bool cached = false;
};

struct WallpaperDepth::Decoded {
  enum class Outcome : std::uint8_t { Picture, Changed, Animated, Unusable };
  Outcome outcome = Outcome::Unusable;
  std::string key;
  std::string input; // the helper's stdin
  std::string error;
  int width = 0;
  int height = 0;
  int sourceWidth = 0;
  int sourceHeight = 0;
};

struct WallpaperDepth::Written {
  enum class Outcome : std::uint8_t { Saved, Changed, Unsaved };
  Outcome outcome = Outcome::Unsaved;
  std::string key;
  std::string file;
  std::string error;
};

std::filesystem::path WallpaperDepth::defaultCacheDir() {
  const std::string cache = xdg::cacheHome();
  return cache.empty() ? std::filesystem::path{} : std::filesystem::path(cache) / "andromeda" / "wallpaper-depth";
}

std::optional<std::filesystem::path>
WallpaperDepth::maskFileFor(const std::filesystem::path& cacheDir, const std::string& wallpaperPath) {
  const std::string key = fileKey(wallpaperPath);
  if (cacheDir.empty() || key.empty()) {
    return std::nullopt;
  }
  return maskFile(cacheDir, key);
}

std::filesystem::path WallpaperDepth::pictureFileFor(const std::filesystem::path& maskFile) {
  auto picture = maskFile;
  picture.replace_extension(kPictureSuffix);
  return picture;
}

WallpaperDepth::WallpaperDepth(
    std::string helperPath, std::string modelPath, std::filesystem::path cacheDir, StartHelper startHelper,
    std::function<bool()> allowed
)
    : m_helperPath(std::move(helperPath)), m_modelPath(std::move(modelPath)), m_cacheDir(std::move(cacheDir)),
      m_startHelper(std::move(startHelper)), m_allowed(std::move(allowed)) {}

WallpaperDepth::~WallpaperDepth() {
  if (m_cancel != nullptr) {
    m_cancel->store(true);
  }
}

WallpaperDepth::State WallpaperDepth::transition(State from, Event event) noexcept {
  switch (from) {
  case State::Unknown:
    return event == Event::Check ? State::Looking : from;
  case State::Looking:
    if (event == Event::Cached) {
      return State::Ready;
    }
    if (event == Event::Missing) {
      return State::Waiting;
    }
    if (event == Event::Broke) {
      return State::Failed;
    }
    return event == Event::Forget ? State::Unknown : from;
  case State::Waiting:
    if (event == Event::Check) {
      return State::Looking;
    }
    if (event == Event::Start) {
      return State::Running;
    }
    return event == Event::Forget ? State::Unknown : from;
  case State::Running:
    if (event == Event::Defer) {
      return State::Waiting;
    }
    if (event == Event::Done) {
      return State::Ready;
    }
    if (event == Event::Broke) {
      return State::Failed;
    }
    return event == Event::Forget ? State::Unknown : from;
  case State::Ready:
  case State::Failed:
    return event == Event::Check ? State::Looking : from;
  }
  return from;
}

void WallpaperDepth::setWanted(bool wanted) {
  if (m_wanted == wanted) {
    return;
  }
  m_wanted = wanted;
  if (wanted) {
    for (const std::string& path : m_shown) {
      check(path, m_entries[path]);
    }
  } else {
    if (m_cancel != nullptr) {
      m_cancel->store(true);
    }
    for (auto& [path, entry] : m_entries) {
      if (entry.state == State::Looking || entry.state == State::Waiting || entry.state == State::Running) {
        entry.lookup = 0;
        setMask(path, entry, std::nullopt);
        apply(entry, Event::Forget);
      }
    }
  }
  flush();
}

void WallpaperDepth::setWallpapers(std::vector<std::string> paths) {
  m_shown.clear();
  for (std::string& path : paths) {
    if (DirectoryScanner::isImagePath(path) && !shown(path)) {
      m_shown.push_back(std::move(path));
    }
  }
  std::erase_if(m_entries, [this](auto& item) {
    auto& [path, entry] = item;
    if (shown(path) || entry.state == State::Running) {
      return false;
    }
    if (!entry.failedKey) {
      return true;
    }
    entry.lookup = 0;
    apply(entry, Event::Broke);
    return false;
  });
  if (m_wanted) {
    for (const std::string& path : m_shown) {
      check(path, m_entries[path]);
    }
  }
  flush();
}

void WallpaperDepth::allowedChanged() {
  pump();
  flush();
}

std::optional<std::string> WallpaperDepth::maskPath(const std::string& wallpaperPath) const {
  const auto it = m_entries.find(wallpaperPath);
  return it == m_entries.end() ? std::nullopt : it->second.mask;
}

std::optional<WallpaperDepth::State> WallpaperDepth::state(const std::string& wallpaperPath) const {
  const auto it = m_entries.find(wallpaperPath);
  return it == m_entries.end() ? std::nullopt : std::optional(it->second.state);
}

WallpaperDepth::Status WallpaperDepth::status(const std::string& wallpaperPath) const {
  const auto it = m_entries.find(wallpaperPath);
  if (it == m_entries.end()) {
    return DirectoryScanner::isImagePath(wallpaperPath) ? Status::Making : Status::Unreadable;
  }
  switch (it->second.state) {
  case State::Ready:
    return Status::Ready;
  case State::Failed:
    return it->second.animated ? Status::Moving : Status::Unreadable;
  case State::Waiting:
    return m_busy || m_allowed() ? Status::Making : Status::NotAllowed;
  case State::Unknown:
  case State::Looking:
  case State::Running:
    break;
  }
  return Status::Making;
}

bool WallpaperDepth::waiting() const {
  return std::ranges::any_of(m_shown, [this](const std::string& path) { return state(path) == State::Waiting; });
}

bool WallpaperDepth::shown(const std::string& path) const { return std::ranges::contains(m_shown, path); }

// Asks the disk which version of the file is there; a mask already given out stays until the answer.
void WallpaperDepth::check(const std::string& path, Entry& entry) {
  if (entry.state == State::Running) {
    return;
  }
  apply(entry, Event::Check);
  entry.lookup = ++m_lookups;
  BlockingPool::instance().run<Lookup>(
      path, m_alive,
      [path, dir = m_cacheDir] {
        Lookup result{.key = fileKey(path)};
        if (!result.key.empty()) {
          const auto file = maskFile(dir, result.key);
          std::error_code ec;
          result.cached = std::filesystem::is_regular_file(file, ec)
              && std::filesystem::is_regular_file(pictureFileFor(file), ec);
          if (result.cached) {
            // The time of last use; prune() drops the oldest.
            std::filesystem::last_write_time(file, std::filesystem::file_time_type::clock::now(), ec);
          }
        }
        return result;
      },
      [this, path, lookup = entry.lookup](Lookup result) { onLookup(path, lookup, result); }
  );
}

void WallpaperDepth::onLookup(const std::string& path, std::uint64_t lookup, const Lookup& result) {
  const auto it = m_entries.find(path);
  if (it == m_entries.end() || it->second.lookup != lookup) {
    return;
  }
  Entry& entry = it->second;
  if (result.key.empty()) {
    fail(path, entry, result.key, "cannot read the file");
  } else if (entry.failedKey == result.key) {
    apply(entry, Event::Broke);
  } else if (result.cached) {
    entry.failedKey.reset();
    apply(entry, Event::Cached);
    setMask(path, entry, maskFile(m_cacheDir, result.key).string());
  } else {
    entry.failedKey.reset();
    entry.key = result.key;
    apply(entry, Event::Missing);
    setMask(path, entry, std::nullopt);
    pump();
  }
  flush();
}

void WallpaperDepth::pump() {
  if (!m_wanted || m_busy || !m_allowed()) {
    return;
  }
  const auto next =
      std::ranges::find_if(m_shown, [this](const std::string& path) { return state(path) == State::Waiting; });
  if (next == m_shown.end()) {
    return;
  }
  Entry& entry = m_entries.at(*next);
  apply(entry, Event::Start);
  m_busy = true;
  m_cancel = std::make_shared<std::atomic<bool>>(false);
  BlockingPool::instance().run<Decoded>(
      *next, m_alive,
      [path = *next, key = entry.key, cancel = m_cancel] {
        Decoded decoded{.key = key};
        if (cancel->load()) {
          return decoded;
        }
        // What stands in front in a live wallpaper would stay behind as it moves on.
        const bool animated = wallpaper_library::mayMove(path) || isAnimated(FileUtils::readBinaryFile(path));
        const auto image = loadImageFile(path, kLongSide);
        // After the reads: the key then names what was read, also when the file was replaced in between.
        if (fileKey(path) != key) {
          decoded.outcome = Decoded::Outcome::Changed;
          return decoded;
        }
        if (animated) {
          decoded.outcome = Decoded::Outcome::Animated;
          return decoded;
        }
        if (!image) {
          decoded.error = image.error();
          return decoded;
        }
        if (std::min(image->width, image->height) < kMinSide) {
          decoded.error = std::format("too small ({}x{})", image->width, image->height);
          return decoded;
        }
        decoded.outcome = Decoded::Outcome::Picture;
        decoded.width = image->width;
        decoded.height = image->height;
        decoded.sourceWidth = image->sourceWidth;
        decoded.sourceHeight = image->sourceHeight;
        decoded.input = "ADP1";
        for (const int side : {image->width, image->height}) {
          for (unsigned shift = 0; shift < 32; shift += 8) {
            decoded.input.push_back(static_cast<char>((static_cast<std::uint32_t>(side) >> shift) & 0xffU));
          }
        }
        const std::size_t header = decoded.input.size();
        const std::size_t pixels = static_cast<std::size_t>(image->width) * static_cast<std::size_t>(image->height);
        decoded.input.resize(header + pixels * 3);
        for (std::size_t i = 0; i < pixels; ++i) {
          std::memcpy(decoded.input.data() + header + i * 3, image->rgba.data() + i * 4, 3);
        }
        return decoded;
      },
      [this, path = *next, cancel = m_cancel](Decoded decoded) { onDecoded(path, cancel, std::move(decoded)); }
  );
}

void WallpaperDepth::onDecoded(const std::string& path, const Cancel& cancel, Decoded decoded) {
  if (cancel->load()) {
    endJob(path);
    return;
  }
  Entry& entry = m_entries.at(path);
  switch (decoded.outcome) {
  case Decoded::Outcome::Picture:
    if (m_allowed()) {
      launch(path, cancel, std::move(decoded));
      return;
    }
    apply(entry, Event::Defer);
    break;
  case Decoded::Outcome::Changed:
    apply(entry, Event::Forget);
    break;
  case Decoded::Outcome::Animated:
    entry.failedKey = decoded.key;
    entry.animated = true;
    apply(entry, Event::Broke);
    m_dirty = m_dirty || shown(path);
    break;
  case Decoded::Outcome::Unusable:
    fail(path, entry, decoded.key, decoded.error);
    break;
  }
  endJob(path);
}

void WallpaperDepth::launch(const std::string& path, const Cancel& cancel, Decoded decoded) {
  const std::size_t expected = static_cast<std::size_t>(decoded.width) * static_cast<std::size_t>(decoded.height);
  process::RunOptions options;
  options.timeout = kTimeout;
  options.cancel = cancel;
  options.maxOutputBytes = 4096; // stderr; the mask arrives through the callback, whole
  options.stdinData = decoded.input;

  // RunResult::out loses trailing newline bytes, which a mask can end in.
  auto mask = std::make_shared<std::string>();
  process::RunCallbacks callbacks;
  callbacks.stdOut = [mask, expected](std::string_view chunk) {
    mask->append(chunk.substr(0, expected + 1 - std::min(mask->size(), expected + 1)));
  };
  callbacks.onExit = [this, alive = std::weak_ptr<void>(m_alive), path, cancel, decoded, mask,
                      expected](process::RunResult result) {
    if (alive.expired()) {
      return;
    }
    if (cancel->load()) {
      endJob(path);
      return;
    }
    if (result && mask->size() == expected) {
      write(path, cancel, decoded, std::move(*mask));
      return;
    }
    const std::string reason = result.timedOut ? std::string("the helper timed out")
        : result.exitCode != 0 ? std::format("the helper exited with {} {}", result.exitCode, result.err)
                               : std::string("the helper returned a mask of the wrong size");
    fail(path, m_entries.at(path), decoded.key, reason);
    endJob(path);
  };
  if (!m_startHelper({m_helperPath, m_modelPath}, std::move(callbacks), std::move(options))) {
    fail(path, m_entries.at(path), decoded.key, "cannot start the helper");
    endJob(path);
  }
}

void WallpaperDepth::write(const std::string& path, const Cancel& cancel, const Decoded& decoded, std::string mask) {
  BlockingPool::instance().run<Written>(
      path, m_alive,
      [path, cancel, dir = m_cacheDir, key = decoded.key, width = decoded.width, height = decoded.height,
       sourceWidth = decoded.sourceWidth, sourceHeight = decoded.sourceHeight, input = decoded.input,
       mask = std::move(mask)]() mutable {
        Written written{.key = key};
        if (cancel->load()) {
          return written;
        }
        // The picture the helper saw (the end of its input), with the mask in alpha.
        const std::size_t pixels = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
        const std::size_t header = input.size() - pixels * 3;
        std::string picture(pixels * 4, '\0');
        for (std::size_t i = 0; i < pixels; ++i) {
          std::memcpy(picture.data() + i * 4, input.data() + header + i * 3, 3);
          picture[i * 4 + 3] = mask[i];
        }
        std::string picturePng;
        if (stbi_write_png_to_func(appendPng, &picturePng, width, height, 4, picture.data(), width * 4) == 0) {
          written.error = "cannot encode the picture";
          return written;
        }
        // The wallpaper mask loader accepts only a mask of the wallpaper's own size; it reads the first channel.
        if (width != sourceWidth || height != sourceHeight) {
          std::string full(static_cast<std::size_t>(sourceWidth) * static_cast<std::size_t>(sourceHeight), '\0');
          if (stbir_resize_uint8_linear(
                  reinterpret_cast<const unsigned char*>(mask.data()), width, height, 0,
                  reinterpret_cast<unsigned char*>(full.data()), sourceWidth, sourceHeight, 0, STBIR_1CHANNEL
              )
              == nullptr) {
            written.error = "cannot resize the mask";
            return written;
          }
          mask = std::move(full);
        }
        std::string png;
        if (stbi_write_png_to_func(appendPng, &png, sourceWidth, sourceHeight, 1, mask.data(), sourceWidth) == 0) {
          written.error = "cannot encode the mask";
          return written;
        }
        if (fileKey(path) != key) {
          written.outcome = Written::Outcome::Changed;
          return written;
        }
        const auto file = maskFile(dir, key);
        // The mask last: whoever finds it finds its picture.
        if (!andromeda::writeFileReplacing(pictureFileFor(file), picturePng)
            || !andromeda::writeFileReplacing(file, png)) {
          written.error = "cannot write the mask";
          return written;
        }
        prune(dir, file);
        written.outcome = Written::Outcome::Saved;
        written.file = file.string();
        return written;
      },
      [this, path, cancel](Written written) { onWritten(path, cancel, written); }
  );
}

void WallpaperDepth::onWritten(const std::string& path, const Cancel& cancel, const Written& written) {
  if (cancel->load()) {
    endJob(path);
    return;
  }
  Entry& entry = m_entries.at(path);
  switch (written.outcome) {
  case Written::Outcome::Saved:
    apply(entry, Event::Done);
    setMask(path, entry, written.file);
    break;
  case Written::Outcome::Changed:
    apply(entry, Event::Forget);
    break;
  case Written::Outcome::Unsaved:
    fail(path, entry, written.key, written.error);
    break;
  }
  endJob(path);
}

void WallpaperDepth::setMask(const std::string& path, Entry& entry, std::optional<std::string> mask) {
  if (entry.mask == mask) {
    return;
  }
  entry.mask = std::move(mask);
  m_dirty = m_dirty || shown(path);
}

void WallpaperDepth::fail(const std::string& path, Entry& entry, const std::string& key, const std::string& reason) {
  if (entry.failedKey != key) {
    kLog.warn("no mask for {}: {}", path, reason);
  }
  m_dirty = m_dirty || (shown(path) && entry.failedKey != key);
  entry.failedKey = key;
  entry.animated = false;
  apply(entry, Event::Broke);
  setMask(path, entry, std::nullopt);
}

// Frees the single job slot. A cancelled job's wallpaper was reset when it was cancelled.
void WallpaperDepth::endJob(const std::string& path) {
  m_busy = false;
  if (!m_cancel->load()) {
    const auto it = m_entries.find(path);
    Entry& entry = it->second;
    if (shown(path)) {
      if (entry.state == State::Unknown) {
        check(path, entry);
      }
    } else if (!entry.failedKey) {
      m_entries.erase(it);
    }
  }
  pump();
  flush();
}

void WallpaperDepth::flush() {
  if (std::exchange(m_dirty, false)) {
    m_changed.emit();
  }
}
