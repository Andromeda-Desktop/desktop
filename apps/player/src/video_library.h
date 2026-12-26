#pragma once

#include "library_search.h"
#include "render/core/thumbnail_pipeline.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

struct VideoFile {
  std::filesystem::path path;
  std::string name; // file stem
  std::int64_t mtimeNs = 0;
  bool operator==(const VideoFile&) const = default;
};

// The videos of one folder that holds more than one, in the order of their names; or the ones that stand alone, the
// newest first, without a title.
struct VideoGroup {
  std::string title;
  std::vector<VideoFile> videos;
  bool operator==(const VideoGroup&) const = default;
};

// The files in the Videos folder and the folders under it. A scan reads names and dates alone; the length of a video is
// read when somebody looks at it, and kept in the cache file until the file changes.
class VideoLibrary {
public:
  VideoLibrary(std::filesystem::path root, std::filesystem::path cacheFile);
  ~VideoLibrary() { *m_alive = false; }

  VideoLibrary(const VideoLibrary&) = delete;
  VideoLibrary& operator=(const VideoLibrary&) = delete;

  // `done` runs on the loop thread when the videos are others than before, and after the first scan. `finished` runs
  // before that after every scan, with folders() new.
  void scan(std::function<void()> done, std::function<void()> finished = {});
  [[nodiscard]] bool scanning() const noexcept { return m_scanning; }

  [[nodiscard]] const std::vector<VideoGroup>& groups() const noexcept { return m_groups; }
  [[nodiscard]] std::size_t count() const noexcept { return m_count; }
  [[nodiscard]] const std::filesystem::path& root() const noexcept { return m_root; }
  [[nodiscard]] const std::vector<std::filesystem::path>& folders() const noexcept { return m_folders; }
  [[nodiscard]] std::vector<const VideoFile*> newest(std::size_t most) const;
  [[nodiscard]] std::vector<const VideoFile*> search(std::string_view query) const;

  // The length in seconds, 0 when the file does not say. nullopt while it is read: `lengthsRead` runs when some are.
  [[nodiscard]] std::optional<double> length(const VideoFile& video);
  void setLengthsRead(std::function<void()> read) { m_lengthsRead = std::move(read); }

  // The loose videos first, then the folders, the one with the newest video first.
  [[nodiscard]] static std::vector<VideoGroup> group(std::vector<VideoFile> videos, const std::filesystem::path& root);
  [[nodiscard]] static double readLength(const std::filesystem::path& path);
  // A frame of the video that fits `targetPx`: from the pictures that Files keeps, else made and kept. Blocking.
  [[nodiscard]] static std::optional<thumbnail_pipeline::Pixels> picture(const std::string& path, int targetPx);

private:
  struct Length {
    std::int64_t mtimeNs = 0;
    double seconds = 0.0;
  };
  using Lengths = std::unordered_map<std::string, Length>;
  struct Result {
    std::vector<VideoGroup> groups;
    std::vector<std::filesystem::path> folders;
    std::unique_ptr<Lengths> lengths; // of the cache file, for the first scan
  };
  [[nodiscard]] static Lengths readCache(const std::filesystem::path& file);
  void writeCache();
  void readLengths();

  std::filesystem::path m_root;
  std::filesystem::path m_cacheFile;
  std::vector<VideoGroup> m_groups;
  std::size_t m_count = 0;
  std::vector<std::filesystem::path> m_folders;
  std::vector<const VideoFile*> m_all; // in m_groups
  NameSearch m_search;
  Lengths m_lengths;
  std::vector<VideoFile> m_wanted; // the last one first: it is what is on the screen now
  bool m_reading = false;
  bool m_scanning = false;
  bool m_scanned = false;
  std::function<void()> m_lengthsRead;
  std::shared_ptr<std::atomic<bool>> m_alive = std::make_shared<std::atomic<bool>>(true);
};
