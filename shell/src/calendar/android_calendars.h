#pragma once

#include "calendar/calendar_types.h"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The calendars that Android apps of this computer share, as `droiduin calendar export` prints them. Only to read: the
// apps keep them.
namespace calendar {

  struct AndroidCalendar {
    CalendarSource source;
    std::string colorHex;
    std::string ics;
  };

  struct AndroidCalendars {
    std::filesystem::path databases; // its files change with every event
    std::vector<AndroidCalendar> calendars;
  };

  // nullopt for anything that is not that command's answer.
  [[nodiscard]] std::optional<AndroidCalendars> parseAndroidCalendars(std::string_view json);

} // namespace calendar
