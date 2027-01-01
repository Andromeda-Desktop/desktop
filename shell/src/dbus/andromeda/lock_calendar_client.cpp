#include "dbus/andromeda/lock_calendar_client.h"

#include "core/log.h"
#include "dbus/session_bus.h"

#include <ctime>
#include <exception>
#include <format>
#include <nlohmann/json.hpp>
#include <optional>
#include <sdbus-c++/sdbus-c++.h>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace {

  using namespace std::chrono;

  constexpr Logger kLog("lock");

  const sdbus::ServiceName kShellBusName{"org.andromeda.Shell1"};
  const sdbus::ObjectPath kCalendarPath{"/org/andromeda/Calendar1"};
  constexpr auto kInterface = "org.andromeda.Calendar1";
  // The card shows the month of today and what comes next.
  constexpr days kBefore{38};
  constexpr days kAfter{60};

  local_days dayOf(system_clock::time_point at) {
    const std::time_t raw = system_clock::to_time_t(at);
    std::tm tm{};
    localtime_r(&raw, &tm);
    return local_days{
        year{tm.tm_year + 1900} / month{static_cast<unsigned>(tm.tm_mon + 1)} / day{static_cast<unsigned>(tm.tm_mday)}
    };
  }

  // Calendar1 writes times on this computer's clock.
  system_clock::time_point timeFrom(const std::string& text) {
    local_seconds at{};
    std::istringstream in{text};
    in >> std::chrono::parse(text.contains('T') ? "%FT%R" : "%F", at);
    if (in.fail()) {
      throw std::invalid_argument("not a time: " + text);
    }
    const auto date = floor<days>(at);
    const year_month_day ymd{date};
    const hh_mm_ss time{at - date};
    std::tm tm{};
    tm.tm_year = static_cast<int>(ymd.year()) - 1900;
    tm.tm_mon = static_cast<int>(static_cast<unsigned>(ymd.month())) - 1;
    tm.tm_mday = static_cast<int>(static_cast<unsigned>(ymd.day()));
    tm.tm_hour = static_cast<int>(time.hours().count());
    tm.tm_min = static_cast<int>(time.minutes().count());
    tm.tm_isdst = -1;
    return system_clock::from_time_t(std::mktime(&tm));
  }

} // namespace

LockCalendarClient::LockCalendarClient(SessionBus& bus) {
  m_ownerMatch = NameOwnerWatch::changes(
      bus.connection(), kShellBusName,
      [this](const std::string& /*name*/, const std::string& /*oldOwner*/, const std::string& newOwner) {
        if (!newOwner.empty() && !m_callbacks.empty()) {
          refresh(dayOf(system_clock::now()));
        }
      }
  );
  m_calendar = sdbus::createProxy(bus.connection(), kShellBusName, kCalendarPath);
  m_calendar->uponSignal("Changed").onInterface(kInterface).call([this] {
    if (!m_callbacks.empty()) {
      refresh(dayOf(system_clock::now()));
    }
  });
}

LockCalendarClient::~LockCalendarClient() = default;

std::uint64_t LockCalendarClient::addChangeCallback(std::function<void()> callback) {
  const std::uint64_t id = ++m_nextCallback;
  m_callbacks.emplace(id, std::move(callback));
  if (m_callbacks.size() == 1) {
    refresh(dayOf(system_clock::now()));
  }
  return id;
}

void LockCalendarClient::removeChangeCallback(std::uint64_t id) {
  m_callbacks.erase(id);
  if (m_callbacks.empty()) {
    ++m_asked;
    m_snapshot = {};
  }
}

const CalendarSnapshot& LockCalendarClient::snapshot(system_clock::time_point now) {
  if (const local_days today = dayOf(now); today != m_day && !m_callbacks.empty()) {
    refresh(today);
  }
  return m_snapshot;
}

std::vector<CalendarEvent> LockCalendarClient::parse(std::string_view reply) {
  std::vector<CalendarEvent> events;
  for (const nlohmann::json& each : nlohmann::json::parse(reply)) {
    CalendarEvent event;
    event.id = each.value("id", std::string{});
    event.title = each.value("title", std::string{});
    event.calendarName = each.value("calendar", std::string{});
    event.colorHex = each.value("color", std::string{});
    event.start = timeFrom(each.at("start").get<std::string>());
    event.end = timeFrom(each.at("end").get<std::string>());
    event.allDay = each.value("all_day", false);
    event.declined = each.value("declined", false);
    events.push_back(std::move(event));
  }
  return events;
}

void LockCalendarClient::refresh(local_days today) {
  m_day = today;
  const std::uint64_t asked = ++m_asked;
  m_calendar->callMethodAsync("Events")
      .onInterface(kInterface)
      .withArguments(std::format("{:%F}", today - kBefore), std::format("{:%F}", today + kAfter))
      .uponReplyInvoke([this, asked](std::optional<sdbus::Error> error, const std::string& reply) {
        if (asked != m_asked) {
          return;
        }
        if (error.has_value()) {
          kLog.debug("calendar events unavailable: {}", error->what());
          return;
        }
        try {
          store({.valid = true, .events = parse(reply)});
        } catch (const std::exception& e) {
          kLog.warn("calendar events cannot be read: {}", e.what());
        }
      });
}

void LockCalendarClient::store(CalendarSnapshot snapshot) {
  m_snapshot = std::move(snapshot);
  kLog.debug("lock calendar: {} events", m_snapshot.events.size());
  // A callback may take itself out.
  for (const auto& [id, callback] : std::map(m_callbacks)) {
    callback();
  }
}
