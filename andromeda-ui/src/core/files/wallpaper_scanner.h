#pragma once

#include "util/bounded_cache.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

struct WallpaperEntry {
  std::string name;
  std::filesystem::path absPath;
  bool isDir = false;
  // Cached on the scan worker so date sorting never stats per comparison.
  std::filesystem::file_time_type mtime;
  bool hasMtime = false;
  bool live = false; // moves (wallpaper_library::mayMove)
};

// What the worker saw of a scanned folder.
struct WallpaperDirStamp {
  bool directory = false; // false: there is no folder of that name
  std::uint64_t device = 0;
  std::uint64_t inode = 0;
  std::filesystem::file_time_type modified{};
  bool operator==(const WallpaperDirStamp&) const = default;
};

struct WallpaperScanResult {
  std::string dir;
  std::vector<WallpaperEntry> entries;
  WallpaperDirStamp stamp;
  bool flatten = false;
};

// Looks at and walks wallpaper directories on BlockingPool, so no file call runs on the UI thread. Results land in a
// main-thread cache and fire onComplete().
class WallpaperScanner {
public:
  // Fired on the main thread after a scan lands in the cache, and when a cached folder turns out to have changed.
  using CompletionCallback = std::function<void()>;

  WallpaperScanner() = default;

  WallpaperScanner(const WallpaperScanner&) = delete;
  WallpaperScanner& operator=(const WallpaperScanner&) = delete;

  void setOnComplete(CompletionCallback callback) { m_onComplete = std::move(callback); }

  // Checks (dir, flatten) against its folder on a worker and scans it when it changed. Returns true when cached() has
  // a result to show meanwhile, false while the first one or a changed one is still to come; onComplete() fires then.
  // An empty path caches an empty result and returns true.
  bool requestScan(const std::filesystem::path& dir, bool flatten);

  // Cached result for (dir, flatten), or nullptr. Pure main-thread lookup.
  [[nodiscard]] const WallpaperScanResult* cached(const std::filesystem::path& dir, bool flatten) const;

  // True while a first or a changed result of (dir, flatten) is still to come.
  [[nodiscard]] bool scanning(const std::filesystem::path& dir, bool flatten) const;

  // Drops all cached results so the next requestScan() re-walks.
  void invalidate();

private:
  struct CacheKey {
    std::string dir;
    bool flatten = false;
    bool operator==(const CacheKey& other) const noexcept { return flatten == other.flatten && dir == other.dir; }
  };
  struct CacheKeyHash {
    std::size_t operator()(const CacheKey& k) const noexcept {
      return std::hash<std::string>{}(k.dir) ^ (k.flatten ? 0x9e3779b9U : 0U);
    }
  };

  void unchanged(const CacheKey& key);
  void changed(const CacheKey& key);
  void apply(WallpaperScanResult result);
  [[nodiscard]] static std::size_t resultBytes(const WallpaperScanResult& result);

  // Eight folders and 32 MiB, about 100 000 pictures. Kept while the panel is closed, so it opens with its grid.
  BoundedCache<CacheKey, WallpaperScanResult, CacheKeyHash> m_cache{
      "wallpaper.scans", {.entries = 8, .bytes = 32 * 1024 * 1024}, &WallpaperScanner::resultBytes
  };
  // Keys a worker has; true once it walks a folder that no longer is what the cache holds.
  std::unordered_map<CacheKey, bool, CacheKeyHash> m_pending;
  CompletionCallback m_onComplete;
  // Scans finish on the main loop only while the scanner lives.
  std::shared_ptr<int> m_alive = std::make_shared<int>(0);
};
