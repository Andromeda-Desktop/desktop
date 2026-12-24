#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

class CalendarService;
class ConfigService;
class SessionBus;
class WeatherService;
namespace sdbus {
  class IObject;
}

// org.andromeda.Calendar1 at /org/andromeda/Calendar1, on the shell's bus name org.andromeda.Shell1: the calendars for
// the Time app. The strings are JSON with the fields of the calendar-* commands
// (shell/docs/user/services/calendar.mdx).
//   Events(s from, s to) -> s         Calendars() -> s
//   Add(s), Change(s), Remove(s), Undo(), Redo() -> s id; the reply comes once Events shows the change
//   Day(s date) -> s: {"nepali", "weather"}, each empty when the user does not have it on; the weather is today's
//   Dates(s from, s to) -> s: {"months", "days"}, the names of the Nepali months and [year, month, day] in that
//   calendar
//     for each day; both empty when the user does not have it on
//   Read(s event) -> s: what a form shows of the event that {"id", "occurrence"} names, on the clock of its own time
//   zone Changed(): the events, the calendars or a Day are not what they were
class CalendarBusService {
public:
  // `bus` already owns org.andromeda.Shell1.
  CalendarBusService(SessionBus& bus, CalendarService& calendars, WeatherService& weather, ConfigService& config);
  ~CalendarBusService();
  CalendarBusService(const CalendarBusService&) = delete;
  CalendarBusService& operator=(const CalendarBusService&) = delete;

  // Call after the weather or the calendar settings changed; one signal goes out for many calls in a row.
  void changed();

private:
  [[nodiscard]] std::string day(const std::string& date) const;
  [[nodiscard]] std::string dates(const std::string& from, const std::string& to) const;

  CalendarService& m_calendars;
  WeatherService& m_weather;
  ConfigService& m_config;
  std::unique_ptr<sdbus::IObject> m_object;
  std::uint64_t m_calendarToken = 0;
  bool m_signalPending = false;
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
};
