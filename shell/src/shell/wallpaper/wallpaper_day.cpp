#include "shell/wallpaper/wallpaper_day.h"

#include "config/config_types.h"

#include <algorithm>
#include <array>

namespace wallpaper {

  namespace {
    constexpr int kDay = 24 * 60;
    constexpr int kBeforeSunrise = 30;
    constexpr int kAfterSunrise = 120;
    constexpr int kBeforeSunset = 90;
    constexpr int kAfterSunset = 45;

    int wrapped(int minutes) { return ((minutes % kDay) + kDay) % kDay; }
  } // namespace

  DayTime dayTime(int minute, day_night_schedule::SunTimes sun) {
    // Counted from the start of the morning, so no part runs over midnight.
    const int morning = sun.sunrise - kBeforeSunrise;
    const int light = wrapped(sun.sunset - sun.sunrise);
    const int night = std::min(kBeforeSunrise + light + kAfterSunset, kDay - 1);
    int day = kBeforeSunrise + kAfterSunrise;
    int evening = kBeforeSunrise + light - kBeforeSunset;
    if (day > evening) {
      day = evening = kBeforeSunrise + light / 2;
    }
    const int now = wrapped(minute - morning);
    const auto until = [now](DayPart part, int end) { return DayTime{.part = part, .minutesLeft = end - now}; };
    return now < day    ? until(DayPart::Morning, day)
        : now < evening ? until(DayPart::Day, evening)
        : now < night   ? until(DayPart::Evening, night)
                        : until(DayPart::Night, kDay);
  }

  std::string dayPicture(
      const WallpaperAutomationConfig& pictures, DayPart part, const std::function<bool(const std::string&)>& usable
  ) {
    const std::string& morning = pictures.morning;
    const std::string& day = pictures.day;
    const std::string& evening = pictures.evening;
    const std::string& night = pictures.night;
    using Order = std::array<const std::string*, 4>;
    const Order order = part == DayPart::Morning ? Order{&morning, &day, &evening, &night}
        : part == DayPart::Day                   ? Order{&day, &morning, &evening, &night}
        : part == DayPart::Evening               ? Order{&evening, &day, &morning, &night}
                                                 : Order{&night, &evening, &day, &morning};
    const auto found = std::ranges::find_if(order, [&](const auto* path) { return !path->empty() && usable(*path); });
    return found == order.end() ? std::string() : **found;
  }

} // namespace wallpaper
