#pragma once
#include "shelf/held_files.h"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>

struct FileInfo;
namespace shelf {
  enum class Tab { Recent, Downloads, Screenshots };
  struct Listing {
    Paths paths;
    std::vector<std::size_t> starts;
    std::vector<Time> days; // one time in the day of each section
    std::vector<Time> times; // when each file was used last (recents) or changed
    std::optional<std::pair<std::uint32_t, std::uint32_t>> pixels; // of the newest screenshot
    bool limited = false;
    // Folder browsing can retain the display name separately from the raw path.
    std::vector<std::string> names;
    std::vector<bool> directories;
    std::vector<std::shared_ptr<const FileInfo>> infos;
    [[nodiscard]] bool isDirectory(std::size_t i) const { return i < directories.size() && directories[i]; }
    [[nodiscard]] std::string name(std::size_t i) const {
      return i < names.size() ? names[i] : paths.at(i).filename().string();
    }
  };
  // Main thread: list() runs on a worker, and translations are not for workers.
  std::string dayLabel(Time);
  std::filesystem::path folder(Tab, const std::string& screenshots);
  // What list() reads, as far as it is known without looking at the disk; for BlockingPool's per-mount limit.
  std::vector<std::filesystem::path> readPaths(Tab, const std::string& screenshots);
  Listing list(Tab, const std::string& screenshots, const std::string& query, bool expanded = false);
}
