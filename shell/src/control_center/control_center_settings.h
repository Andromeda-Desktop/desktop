#pragma once

#include <string>
#include <vector>

struct Config;

// [control_center]
struct ControlCenterConfig {

  struct CalendarTabConfig {
    bool showEventsCard = true;
    bool showWeekNumbers = false;
    bool nepaliCalendar = false; // month grid in Bikram Sambat; toggled from the month heading
    bool operator==(const CalendarTabConfig&) const = default;
  };

  std::vector<std::string> quickTiles; // quick-sheet tile ids in order (edit mode); empty = every available tile, default order
  CalendarTabConfig calendarTab;
  bool operator==(const ControlCenterConfig&) const = default;
};

// The Control Center settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const ControlCenterConfig& controlCenterSettings(const Config& config);
