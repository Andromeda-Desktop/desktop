#pragma once

#include "system/day_night_schedule.h"

#include <cstdint>
#include <functional>
#include <string>

struct WallpaperAutomationConfig;

namespace wallpaper {

  enum class DayPart : std::uint8_t { Morning, Day, Evening, Night };

  struct DayTime {
    DayPart part = DayPart::Day;
    int minutesLeft = 1; // until the next part, at least one
  };

  // The part of the day at `minute` after midnight. Morning is from half an hour before sunrise to two hours after it,
  // evening from an hour and a half before sunset to three quarters of an hour after it; on a day too short for both
  // they meet at its middle.
  [[nodiscard]] DayTime dayTime(int minute, day_night_schedule::SunTimes sun);

  // The picture for `part`: its own, or else the one of the nearest part that has one there (`usable`). Empty when none
  // is.
  [[nodiscard]] std::string dayPicture(
      const WallpaperAutomationConfig& pictures, DayPart part, const std::function<bool(const std::string&)>& usable
  );

} // namespace wallpaper
