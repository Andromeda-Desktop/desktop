#pragma once

#include "widgets/widget_grid.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace desktop_cards {

  // One reading of the machine, each from 0 to 1.
  struct SystemReading {
    float cpu = 0.0F;
    float memory = 0.0F;

    bool operator==(const SystemReading&) const = default;
  };

  struct SystemInput {
    // Empty until two samples were taken.
    std::optional<double> cpuPercent;
    int cores = 0;
    double memoryPercent = 0.0;
    std::uint64_t memoryUsedMb = 0;
    std::uint64_t memoryTotalMb = 0;
    std::optional<double> diskPercent;
    std::uint64_t diskFreeBytes = 0;
    double downBytesPerSec = 0.0;
    double upBytesPerSec = 0.0;
    // Oldest first.
    std::vector<SystemReading> history;
  };

  struct SystemMeter {
    std::string name;
    std::string value;
    // "6.2 of 16 GB"; empty where there is nothing to add.
    std::string detail;
    float level = 0.0F;
    // Nearly full: amber.
    bool high = false;

    bool operator==(const SystemMeter&) const = default;
  };

  struct SystemCardData {
    // The processor, the memory and the disk.
    std::vector<SystemMeter> meters;
    std::string down;
    std::string up;
    std::vector<SystemReading> history;

    bool operator==(const SystemCardData&) const = default;
  };

  // The levels are whole percents, so that a card at rest is not drawn again for a hair's breadth.
  [[nodiscard]] SystemCardData systemCard(const SystemInput& input, desktop_widgets::WidgetSize size);

} // namespace desktop_cards
