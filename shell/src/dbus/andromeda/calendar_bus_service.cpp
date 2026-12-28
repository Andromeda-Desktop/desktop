#include "dbus/andromeda/calendar_bus_service.h"

#include "calendar/bikram_sambat.h"
#include "calendar/calendar_commands.h"
#include "calendar/calendar_service.h"
#include "calendar/calendar_view.h"
#include "calendar/local_events.h"
#include "config/config_service.h"
#include "control_center/control_center_settings.h"
#include "core/deferred_call.h"
#include "dbus/session_bus.h"
#include "system/weather_service.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <exception>
#include <format>
#include <nlohmann/json.hpp>
#include <sdbus-c++/sdbus-c++.h>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace {

  using nlohmann::json;

  const sdbus::ObjectPath kObjectPath{"/org/andromeda/Calendar1"};
  constexpr auto kInterface = "org.andromeda.Calendar1";

  sdbus::Error refusal(const std::string& why) {
    return {sdbus::Error::Name{"org.andromeda.Calendar1.Error.Refused"}, why};
  }

  // Runs `call`; what it throws about its input goes to the caller.
  template <typename Call> std::string answered(Call call) {
    try {
      return call();
    } catch (const std::exception& e) {
      throw refusal(e.what());
    }
  }

  std::chrono::local_days dayFrom(const std::string& date) {
    std::chrono::local_days day{};
    std::istringstream in{date};
    in >> std::chrono::parse("%F", day);
    if (in.fail()) {
      throw std::invalid_argument(std::format("not a day: {}", date));
    }
    return day;
  }

  using Reply = std::shared_ptr<sdbus::Result<std::string>>;

  // An edit ends on a worker, and its reply waits for it.
  calendar_commands::Done answerTo(Reply reply) {
    return [reply = std::move(reply)](const calendar::EventEditResult& result) {
      if (const std::string failure = calendar_commands::failure(result); !failure.empty()) {
        reply->returnError(refusal(failure));
      } else {
        reply->returnResults(result.id);
      }
    };
  }

  using Edit = void (*)(CalendarService& calendars, const json& fields, calendar_commands::Done done);

  auto edits(CalendarService& calendars, Edit edit) {
    return [&calendars, edit](sdbus::Result<std::string>&& result, const std::string& text) {
      const auto reply = std::make_shared<sdbus::Result<std::string>>(std::move(result));
      try {
        edit(calendars, json::parse(text), answerTo(reply));
      } catch (const std::exception& e) {
        reply->returnError(refusal(e.what()));
      }
    };
  }

} // namespace

CalendarBusService::CalendarBusService(
    SessionBus& bus, CalendarService& calendars, WeatherService& weather, ConfigService& config
)
    : m_calendars(calendars), m_weather(weather), m_config(config),
      m_object(sdbus::createObject(bus.connection(), kObjectPath)) {
  m_object
      ->addVTable(
          sdbus::registerMethod("Events").implementedAs([this](const std::string& from, const std::string& to) {
            return answered([&] { return calendar_commands::events(m_calendars, from, to); });
          }),
          sdbus::registerMethod("Calendars").implementedAs([this] {
            return calendar_commands::localCalendars(m_calendars);
          }),
          sdbus::registerMethod("Day").implementedAs([this](const std::string& date) {
            return answered([&] { return day(date); });
          }),
          sdbus::registerMethod("Dates").implementedAs([this](const std::string& from, const std::string& to) {
            return answered([&] { return dates(from, to); });
          }),
          sdbus::registerMethod("Read").implementedAs([this](
                                                          sdbus::Result<std::string>&& result, const std::string& text
                                                      ) {
            const auto reply = std::make_shared<sdbus::Result<std::string>>(std::move(result));
            try {
              calendar_commands::read(m_calendars, json::parse(text), [reply](std::string event) {
                if (event.empty()) {
                  reply->returnError(refusal(calendar_commands::failure({.status = calendar::EditStatus::NotFound})));
                } else {
                  reply->returnResults(event);
                }
              });
            } catch (const std::exception& e) {
              reply->returnError(refusal(e.what()));
            }
          }),
          sdbus::registerMethod("Add").implementedAs(edits(m_calendars, calendar_commands::add)),
          sdbus::registerMethod("Change").implementedAs(edits(m_calendars, calendar_commands::change)),
          sdbus::registerMethod("Remove").implementedAs(edits(m_calendars, calendar_commands::remove)),
          sdbus::registerMethod("Undo").implementedAs([this](sdbus::Result<std::string>&& result) {
            m_calendars.undoEdit(answerTo(std::make_shared<sdbus::Result<std::string>>(std::move(result))));
          }),
          sdbus::registerMethod("Redo").implementedAs([this](sdbus::Result<std::string>&& result) {
            m_calendars.redoEdit(answerTo(std::make_shared<sdbus::Result<std::string>>(std::move(result))));
          }),
          sdbus::registerSignal("Changed")
      )
      .forInterface(kInterface);
  m_calendarToken = m_calendars.addChangeCallback([this] { changed(); });
}

CalendarBusService::~CalendarBusService() { m_calendars.removeChangeCallback(m_calendarToken); }

void CalendarBusService::changed() {
  if (std::exchange(m_signalPending, true)) {
    return;
  }
  DeferredCall::callLaterIfAlive(m_alive, [this] {
    m_signalPending = false;
    m_object->emitSignal("Changed").onInterface(kInterface);
  });
}

std::string CalendarBusService::dates(const std::string& from, const std::string& to) const {
  const std::chrono::local_days first = dayFrom(from);
  const std::chrono::local_days end = std::min(dayFrom(to), first + std::chrono::days{800});
  json months = json::array();
  json days = json::array();
  if (controlCenterSettings(m_config.config()).calendarTab.nepaliCalendar) {
    for (int month = 0; month < 12; ++month) {
      months.push_back(bikram_sambat::monthName(month));
    }
    for (std::chrono::local_days day = first; day < end; day += std::chrono::days{1}) {
      const auto nepali = bikram_sambat::fromGregorian(std::chrono::sys_days{day.time_since_epoch()});
      if (!nepali.has_value()) {
        days.push_back(nullptr);
        continue;
      }
      days.push_back({nepali->year, nepali->month + 1, nepali->day});
    }
  }
  return json{{"months", std::move(months)}, {"days", std::move(days)}}.dump();
}

std::string CalendarBusService::day(const std::string& date) const {
  using namespace std::chrono;
  const year_month_day ymd{dayFrom(date)};
  json out{{"nepali", ""}, {"weather", ""}};
  if (controlCenterSettings(m_config.config()).calendarTab.nepaliCalendar) {
    out["nepali"] = calendar_view::nepaliDateText(
        {.year = static_cast<int>(ymd.year()),
         .month = static_cast<int>(static_cast<unsigned>(ymd.month())) - 1,
         .day = static_cast<int>(static_cast<unsigned>(ymd.day()))}
    );
  }
  if (const auto today = calendar_view::stateForOffset(0).current; m_weather.enabled()
      && m_weather.hasData()
      && today.year == static_cast<int>(ymd.year())
      && today.month + 1 == static_cast<int>(static_cast<unsigned>(ymd.month()))
      && today.day == static_cast<int>(static_cast<unsigned>(ymd.day()))) {
    const WeatherCurrentConditions& now = m_weather.snapshot().current;
    out["weather"] = std::format(
        "{}, {}°", WeatherService::shortDescriptionForCode(now.weatherCode),
        static_cast<int>(std::lround(m_weather.displayTemperature(now.temperatureC)))
    );
  }
  return out.dump();
}
