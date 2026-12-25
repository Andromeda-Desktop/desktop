#pragma once

#include <functional>
#include <nlohmann/json_fwd.hpp>
#include <string>

class CalendarService;
namespace calendar {
  struct EventEditResult;
}

// The calendar as JSON text, for the command line (calendar_ipc) and the session bus (calendar_bus_service): the fields
// are those of shell/docs/user/services/calendar.mdx. Input that cannot be read throws std::exception.
namespace calendar_commands {

  using Done = std::function<void(const calendar::EventEditResult& result)>;

  // The events from one day or time up to another. Empty: seven days from today.
  [[nodiscard]] std::string events(const CalendarService& calendars, const std::string& from, const std::string& to);
  // The calendars on this computer that take events.
  [[nodiscard]] std::string localCalendars(const CalendarService& calendars);
  void add(CalendarService& calendars, const nlohmann::json& fields, Done done);
  void change(CalendarService& calendars, const nlohmann::json& fields, Done done);
  void remove(CalendarService& calendars, const nlohmann::json& fields, Done done);
  // The event as a form shows it, with its rule, reminders and notes, on the clock of its own time zone; empty text
  // when it is gone.
  void read(CalendarService& calendars, const nlohmann::json& fields, std::function<void(std::string text)> done);

  // Why an edit did not happen, in words; empty when it did.
  [[nodiscard]] std::string failure(const calendar::EventEditResult& result);

} // namespace calendar_commands
