#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The shared GTK/Qt recent-files list (Files > Recents), local paths, newest use (else change) first.
namespace recent_files {

  using Entry = std::pair<std::int64_t, std::string>;

  // Any thread; the list is read again only after the file changed.
  [[nodiscard]] std::shared_ptr<const std::vector<Entry>> entries();

  // The paths entries() read last, without looking at the disk; none before the first read.
  [[nodiscard]] std::vector<std::filesystem::path> knownPaths();

} // namespace recent_files
