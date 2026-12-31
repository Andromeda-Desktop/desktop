#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <optional>
#include <vector>

// Keeps the folders of <cache>/andromeda from growing for ever: the least recently used files go first.
namespace cache_limits {

  struct Entry {
    std::filesystem::path path;
    std::uint64_t bytes = 0;
    std::chrono::sys_seconds lastUse; // the newer of the access and the modification time
  };

  struct Limit {
    std::uint64_t maxBytes = std::numeric_limits<std::uint64_t>::max();
    std::optional<std::chrono::seconds> maxAge; // unused for longer goes, whatever the size
  };

  // The paths to delete, least recently used first. A file used in the last hour is never among them.
  [[nodiscard]] std::vector<std::filesystem::path>
  plan(std::vector<Entry> entries, const Limit& limit, std::chrono::sys_seconds now);

  // Applies `limit` to the regular files in and below base/folder; no link and no other file system is entered below
  // `base`. Blocking.
  void trim(
      const std::filesystem::path& base, const std::filesystem::path& folder, const Limit& limit,
      std::chrono::sys_seconds now
  );

  // Every limited folder below cacheHome/andromeda. Blocking.
  void trimAll(const std::filesystem::path& cacheHome, std::chrono::sys_seconds now);

} // namespace cache_limits
