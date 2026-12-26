#pragma once

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

namespace viewer {

  // A document the Viewer remembers: where it was left, and when.
  struct ReadingEntry {
    std::string key; // of its saved view
    std::filesystem::path path;
    std::size_t page = 0; // 0-based
    std::size_t pages = 0;
    std::int64_t time = 0; // unix seconds
    // How far in, 0 to 1; 0 on the first page and in a document of one page.
    [[nodiscard]] float progress() const;
  };

  // The documents without the ones known to be gone, the last one read first.
  [[nodiscard]] std::vector<ReadingEntry> readingList(std::vector<ReadingEntry> remembered,
                                                      const std::set<std::filesystem::path>& gone);
  // Which of these files are no longer there. It asks the disk: a network drive that stopped answering blocks it.
  [[nodiscard]] std::set<std::filesystem::path> goneFiles(const std::vector<std::filesystem::path>& paths);

  enum class ReadOn : std::uint8_t { Today, Yesterday, ThisWeek, Earlier };
  [[nodiscard]] ReadOn readOn(std::time_t then, std::time_t now);

  // A grid of covers in a pane: the first column starts at the inset, the last one ends at it.
  struct CoverGrid {
    std::size_t columns = 1;
    std::size_t rows = 1;
    float step = 0.0F; // from one column's left edge to the next
    // Every length in the same unit. `gap` is the least room between two columns, `rowGap` the room between two rows.
    [[nodiscard]] static CoverGrid fit(float width, float height, float cover, float rowHeight, float gap, float rowGap);
    static constexpr std::size_t kMostColumns = 6;
    static constexpr std::size_t kMostRows = 3;
  };

} // namespace viewer
