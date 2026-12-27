#pragma once

#include "system/day_night_schedule.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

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

  // The part whose picture was shown last, kept over a login: a wallpaper picked by hand after that stays until the
  // next part. `until` is the wall clock second that part ends.
  [[nodiscard]] std::string keepShown(DayPart part, std::int64_t until, std::string_view picture);
  // Whether `kept` says that `picture` was shown for `part`, which has not ended since.
  [[nodiscard]] bool wasShown(std::string_view kept, DayPart part, std::int64_t now, std::string_view picture);

  // Whether pictures that change every `interval` seconds change at `now`; `last` is the wall clock second of the last
  // change, negative before the first. A clock set back to before `last` starts the interval again.
  [[nodiscard]] constexpr bool rotationDue(std::int64_t& last, std::int64_t now, std::int64_t interval) {
    last = std::min(last, now);
    return last < 0 || now - last >= interval;
  }

} // namespace wallpaper
