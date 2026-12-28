#pragma once

#include "system/activity_service.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// What the card behind the stats pill works out from the readings.
namespace stats_card {

  enum class Heat : std::uint8_t { Cool, Warm, Hot };

  // Judged on the whole degrees the card shows.
  [[nodiscard]] inline Heat heat(double celsius) {
    const long degrees = std::lround(celsius);
    return degrees < 60 ? Heat::Cool : degrees < 80 ? Heat::Warm : Heat::Hot;
  }

  // The user's apps, not the services, with the most memory first; `count` at most.
  [[nodiscard]] inline std::vector<const ActivityRow*> mostMemory(std::span<const ActivityRow> rows, std::size_t count) {
    std::vector<const ActivityRow*> out;
    for (const ActivityRow& row : rows) {
      if (row.hasWindow || !row.appId.empty()) {
        out.push_back(&row);
      }
    }
    std::ranges::stable_sort(out, std::ranges::greater{}, [](const ActivityRow* row) { return row->memoryBytes; });
    out.resize(std::min(out.size(), count));
    return out;
  }

} // namespace stats_card
