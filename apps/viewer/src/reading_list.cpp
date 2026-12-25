#include "reading_list.h"

#include <algorithm>
#include <system_error>

namespace viewer {

  float ReadingEntry::progress() const {
    return page == 0 || pages < 2 ? 0.0F : std::min(1.0F, static_cast<float>(page + 1) / static_cast<float>(pages));
  }

  std::vector<ReadingEntry> readingList(std::vector<ReadingEntry> remembered, const std::set<std::filesystem::path>& gone) {
    std::erase_if(remembered, [&](const ReadingEntry& entry) { return !entry.path.is_absolute() || gone.contains(entry.path); });
    std::ranges::stable_sort(remembered, std::ranges::greater{}, &ReadingEntry::time);
    return remembered;
  }

  std::set<std::filesystem::path> goneFiles(const std::vector<std::filesystem::path>& paths) {
    std::set<std::filesystem::path> gone;
    for (const auto& path : paths) {
      std::error_code ec;
      if (!std::filesystem::is_regular_file(path, ec)) {
        gone.insert(path);
      }
    }
    return gone;
  }

  ReadOn readOn(std::time_t then, std::time_t now) {
    std::tm day{};
    localtime_r(&now, &day);
    day.tm_hour = day.tm_min = day.tm_sec = 0;
    day.tm_isdst = -1;
    const auto midnight = [&](int ago) {
      std::tm at = day;
      at.tm_mday -= ago;
      return std::mktime(&at);
    };
    return then >= midnight(0) ? ReadOn::Today : then >= midnight(1) ? ReadOn::Yesterday
         : then >= midnight(6) ? ReadOn::ThisWeek : ReadOn::Earlier;
  }

  CoverGrid CoverGrid::fit(float width, float height, float cover, float rowHeight, float gap, float rowGap) {
    const auto count = [](float room, float item, float between, std::size_t most) {
      const float fits = (room + between) / (item + between);
      return fits < 2.0F ? std::size_t{1} : std::min(most, static_cast<std::size_t>(fits));
    };
    CoverGrid grid;
    grid.columns = count(width, cover, gap, kMostColumns);
    grid.rows = count(height, rowHeight, rowGap, kMostRows);
    grid.step = grid.columns > 1 ? (width - cover) / static_cast<float>(grid.columns - 1) : 0.0F;
    return grid;
  }

} // namespace viewer
