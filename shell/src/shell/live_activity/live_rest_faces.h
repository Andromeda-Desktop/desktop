#pragma once

#include "calendar/calendar_types.h"
#include "system/weather_service.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <optional>
#include <span>

// What the resting places of a bar say while nothing runs: the weather with its next change, and the next event.
namespace live_rest {

  // WMO codes of drizzle, rain, snow, showers and storms.
  [[nodiscard]] constexpr bool wet(std::int32_t code) noexcept { return code >= 51 && code <= 99; }

  inline constexpr std::size_t kOutlookHours = 12;

  // The first hour, within the next twelve, that turns wet after a dry `now` or dry after a wet one. `hours` starts at
  // the current hour.
  [[nodiscard]] inline std::optional<std::size_t> nextChange(
      std::int32_t now, std::span<const WeatherForecastHour> hours
  ) {
    for (std::size_t i = 1; i < std::min(hours.size(), kOutlookHours + 1); ++i) {
      if (wet(hours[i].weatherCode) != wet(now)) {
        return i;
      }
    }
    return std::nullopt;
  }

  inline constexpr std::chrono::days kEventReach{7};

  // The event that runs now or starts next within a week. A timed one wins over an all-day one of the same day.
  [[nodiscard]] inline const CalendarEvent* nextEvent(
      const std::vector<CalendarEvent>& events, std::chrono::system_clock::time_point now
  ) {
    const CalendarEvent* next = nullptr;
    for (const CalendarEvent& event : events) {
      if (event.declined || event.end <= now || event.start > now + kEventReach) {
        continue;
      }
      if (next == nullptr || (next->allDay && !event.allDay && event.start < next->end)
          || (event.start < next->start && (!event.allDay || next->allDay || event.end <= next->start))) {
        next = &event;
      }
    }
    return next;
  }

} // namespace live_rest
