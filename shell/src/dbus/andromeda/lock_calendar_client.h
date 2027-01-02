#pragma once

#include "calendar/calendar_types.h"
#include "dbus/name_owner_watch.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

class SessionBus;

namespace sdbus {
  class IProxy;
} // namespace sdbus

// Reads org.andromeda.Calendar1 (calendar_bus_service.h) for `noctalia lock`: the events around today. It asks for
// nothing before the first change callback and keeps no event after the last one goes.
class LockCalendarClient {
public:
  explicit LockCalendarClient(SessionBus& bus);
  ~LockCalendarClient();
  LockCalendarClient(const LockCalendarClient&) = delete;
  LockCalendarClient& operator=(const LockCalendarClient&) = delete;

  // Returns what removeChangeCallback takes.
  std::uint64_t addChangeCallback(std::function<void()> callback);
  void removeChangeCallback(std::uint64_t id);
  // Not valid until the shell has answered. Asks again when `now` is on another day than the events are of.
  [[nodiscard]] const CalendarSnapshot& snapshot(std::chrono::system_clock::time_point now);

  // The reply of Calendar1.Events; throws std::exception when it cannot be read.
  [[nodiscard]] static std::vector<CalendarEvent> parse(std::string_view reply);

private:
  void refresh(std::chrono::local_days today);
  void store(CalendarSnapshot snapshot);

  NameOwnerWatch m_ownerMatch;
  std::unique_ptr<sdbus::IProxy> m_calendar;
  std::map<std::uint64_t, std::function<void()>> m_callbacks;
  std::uint64_t m_nextCallback = 0;
  CalendarSnapshot m_snapshot;
  std::chrono::local_days m_day{};
  // Of the last question: an answer to an older one is dropped.
  std::uint64_t m_asked = 0;
};
