#include "core/files/wallpaper_scanner.h"

#include "core/blocking_pool.h"
#include "core/deferred_call.h"
#include "core/files/wallpaper_library.h"
#include "core/log.h"
#include "util/file_utils.h"
#include "util/string_utils.h"

#include <algorithm>
#include <optional>
#include <string>
#include <sys/stat.h>
#include <system_error>
#include <unordered_set>
#include <utility>

namespace {

  constexpr Logger kLog("wp-scan");

  // Pull the entry's modification time from the cached directory_entry metadata
  // so date sorting later never has to stat again.
  void cacheMtime(const std::filesystem::directory_entry& entry, WallpaperEntry& out) {
    std::error_code ec;
    const auto mtime = entry.last_write_time(ec);
    if (!ec) {
      out.mtime = mtime;
      out.hasMtime = true;
    }
  }

  void collectFlat(const std::filesystem::path& dir, std::vector<WallpaperEntry>& out) {
    FileUtils::walkDirectoryTree(
        dir,
        [](const std::filesystem::directory_entry& entry) {
          return !entry.path().filename().string().starts_with('.');
        },
        [&out](const std::filesystem::directory_entry& entry) {
          if (entry.path().filename().string().starts_with('.')) {
            return;
          }
          std::error_code typeEc;
          if (!entry.is_regular_file(typeEc) || typeEc || !wallpaper_library::isPicture(entry.path())) {
            return;
          }
          WallpaperEntry e;
          e.name = entry.path().filename().string();
          e.absPath = entry.path();
          e.isDir = false;
          cacheMtime(entry, e);
          e.live = wallpaper_library::mayMove(e.absPath);
          out.push_back(std::move(e));
        }
    );
  }

  void collectShallow(const std::filesystem::path& dir, std::vector<WallpaperEntry>& out) {
    std::error_code ec;
    for (const auto& entry :
         std::filesystem::directory_iterator(dir, std::filesystem::directory_options::skip_permission_denied, ec)) {
      if (ec) {
        break;
      }
      if (entry.path().filename().string().starts_with('.')) {
        continue;
      }

      std::error_code typeEc;
      if (entry.is_directory(typeEc) && !typeEc) {
        WallpaperEntry e;
        e.name = entry.path().filename().string();
        e.absPath = entry.path();
        e.isDir = true;
        out.push_back(std::move(e));
        continue;
      }
      if (entry.is_regular_file(typeEc) && !typeEc && wallpaper_library::isPicture(entry.path())) {
        WallpaperEntry e;
        e.name = entry.path().filename().string();
        e.absPath = entry.path();
        e.isDir = false;
        cacheMtime(entry, e);
        e.live = wallpaper_library::mayMove(e.absPath);
        out.push_back(std::move(e));
      }
    }
  }

  void sortEntries(std::vector<WallpaperEntry>& entries) {
    // Directories first, then files; natural case-insensitive name order.
    std::ranges::sort(entries, [](const WallpaperEntry& a, const WallpaperEntry& b) {
      if (a.isDir != b.isDir) {
        return a.isDir;
      }
      return StringUtils::naturalCaseInsensitiveLess(a.name, b.name);
    });
  }

  WallpaperDirStamp stampOf(const std::string& dir) {
    struct stat st{};
    if (::stat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
      return {};
    }
    std::error_code ec;
    const auto modified = std::filesystem::last_write_time(dir, ec);
    if (ec) {
      return {};
    }
    return {.directory = true, .device = static_cast<std::uint64_t>(st.st_dev), .inode = st.st_ino, .modified = modified};
  }

  WallpaperScanResult scanDirectory(const std::string& dir, bool flatten, const WallpaperDirStamp& stamp) {
    WallpaperScanResult result;
    result.dir = dir;
    result.flatten = flatten;
    result.stamp = stamp;
    if (!stamp.directory) {
      return result;
    }
    if (flatten) {
      collectFlat(dir, result.entries);
    } else {
      collectShallow(dir, result.entries);
    }
    sortEntries(result.entries);
    return result;
  }

} // namespace

std::size_t WallpaperScanner::resultBytes(const WallpaperScanResult& result) {
  std::size_t bytes = sizeof result + result.dir.size();
  for (const WallpaperEntry& entry : result.entries) {
    bytes += sizeof entry + entry.name.size() + entry.absPath.native().size();
  }
  return bytes;
}

bool WallpaperScanner::requestScan(const std::filesystem::path& dir, bool flatten) {
  CacheKey key{dir.string(), flatten};

  if (dir.empty()) {
    // Cache an empty result so cached() reports "scanned, nothing there".
    m_cache.put(key, scanDirectory(key.dir, flatten, {}));
    m_pending.erase(key);
    return true;
  }

  const WallpaperScanResult* hit = m_cache.find(key);
  if (const auto it = m_pending.find(key); it != m_pending.end()) {
    return hit != nullptr && !it->second;
  }
  m_pending.emplace(key, false);
  const std::optional<WallpaperDirStamp> known = hit != nullptr ? std::optional(hit->stamp) : std::nullopt;

  BlockingPool::instance().run(
      std::filesystem::path(key.dir),
      [this, alive = std::weak_ptr<const void>(m_alive), key, known] {
        const WallpaperDirStamp stamp = stampOf(key.dir);
        if (known == stamp) {
          DeferredCall::callLaterIfAlive(alive, [this, key] { unchanged(key); });
          return;
        }
        if (known.has_value()) {
          DeferredCall::callLaterIfAlive(alive, [this, key] { changed(key); });
        }
        auto result = std::make_shared<WallpaperScanResult>(scanDirectory(key.dir, key.flatten, stamp));
        kLog.debug("scanned {} ({}): {} entries", key.dir, key.flatten ? "flat" : "shallow", result->entries.size());
        DeferredCall::callLaterIfAlive(alive, [this, result] { apply(std::move(*result)); });
      }
  );
  return hit != nullptr;
}

const WallpaperScanResult* WallpaperScanner::cached(const std::filesystem::path& dir, bool flatten) const {
  return m_cache.peek(CacheKey{dir.string(), flatten});
}

bool WallpaperScanner::scanning(const std::filesystem::path& dir, bool flatten) const {
  const CacheKey key{dir.string(), flatten};
  const auto it = m_pending.find(key);
  return it != m_pending.end() && (it->second || m_cache.peek(key) == nullptr);
}

void WallpaperScanner::invalidate() { m_cache.clear(); }

void WallpaperScanner::unchanged(const CacheKey& key) {
  m_pending.erase(key);
  // Dropped or pushed out of the cache while the worker looked.
  if (m_cache.peek(key) == nullptr) {
    requestScan(key.dir, key.flatten);
  }
}

void WallpaperScanner::changed(const CacheKey& key) {
  m_pending[key] = true;
  if (m_onComplete) {
    m_onComplete();
  }
}

void WallpaperScanner::apply(WallpaperScanResult result) {
  CacheKey key{result.dir, result.flatten};
  m_pending.erase(key);
  m_cache.put(std::move(key), std::move(result));
  if (m_onComplete) {
    m_onComplete();
  }
}
