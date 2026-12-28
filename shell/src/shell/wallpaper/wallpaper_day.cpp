#include "shell/wallpaper/wallpaper_day.h"

#include "wallpaper/wallpaper_settings.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <system_error>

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

  std::string keepShown(DayPart part, std::int64_t until, std::string_view picture) {
    return std::format("{} {} {}", static_cast<int>(part), until, picture);
  }

  bool wasShown(std::string_view kept, DayPart part, std::int64_t now, std::string_view picture) {
    const std::size_t first = kept.find(' ');
    const std::size_t second = first == std::string_view::npos ? first : kept.find(' ', first + 1);
    if (second == std::string_view::npos || kept.substr(0, first) != std::to_string(static_cast<int>(part))) {
      return false;
    }
    std::int64_t until = 0;
    const char* end = kept.data() + second;
    const auto parsed = std::from_chars(kept.data() + first + 1, end, until);
    return parsed.ec == std::errc{} && parsed.ptr == end && now < until && kept.substr(second + 1) == picture;
  }

} // namespace wallpaper
