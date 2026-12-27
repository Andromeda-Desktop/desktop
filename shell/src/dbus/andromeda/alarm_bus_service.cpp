#include "dbus/andromeda/alarm_bus_service.h"

#include "alarm/alarm_service.h"
#include "dbus/session_bus.h"
#include "util/json_text.h"

#include <cstdint>
#include <exception>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>

namespace {

  const sdbus::ObjectPath kObjectPath{"/org/andromeda/Alarms1"};
  constexpr auto kInterface = "org.andromeda.Alarms1";

  sdbus::Error refusal(const std::string& why) {
    return {sdbus::Error::Name{"org.andromeda.Alarms1.Error.Refused"}, why};
  }

  std::uint32_t set(AlarmService& alarms, const std::string& text) {
    try {
      const auto fields = nlohmann::json::parse(text);
      if (const auto it = fields.find("id"); it != fields.end()) {
        const auto id = it->get<std::uint32_t>();
        const alarms::Alarm* alarm = alarms.alarms().find(id);
        if (alarm == nullptr) {
          throw refusal("no such alarm");
        }
        if (!alarms.change(id, AlarmService::settingsFrom(fields, *alarm))) {
          throw refusal("these settings make no alarm");
        }
        return id;
      }
      if (!fields.contains("time")) {
        throw refusal("an alarm needs a time");
      }
      const auto id = alarms.add(AlarmService::settingsFrom(fields, {}));
      if (!id.has_value()) {
        throw refusal("there are too many alarms, or these settings make none");
      }
      return *id;
    } catch (const sdbus::Error&) {
      throw;
    } catch (const std::exception& error) {
      throw refusal(error.what());
    }
  }

  auto withId(AlarmService& alarms, bool (AlarmService::*change)(std::uint32_t id)) {
    return [&alarms, change](std::uint32_t id) {
      if (!(alarms.*change)(id)) {
        throw refusal("no such alarm, or it does not ring");
      }
    };
  }

} // namespace

AlarmBusService::AlarmBusService(SessionBus& bus, AlarmService& alarms)
    : m_object(sdbus::createObject(bus.connection(), kObjectPath)) {
  m_object
      ->addVTable(
          sdbus::registerMethod("List").implementedAs([&alarms] { return jsonText(alarms.json()); }),
          sdbus::registerMethod("Set").implementedAs([&alarms](const std::string& text) { return set(alarms, text); }),
          sdbus::registerMethod("Remove").implementedAs(withId(alarms, &AlarmService::remove)),
          sdbus::registerMethod("Stop").implementedAs(withId(alarms, &AlarmService::stop)),
          sdbus::registerMethod("Snooze").implementedAs(withId(alarms, &AlarmService::snooze)),
          sdbus::registerMethod("Play").implementedAs([&alarms](const std::string& sound) {
            if (!alarms.tryOut(sound)) {
              throw refusal("no such sound");
            }
          }),
          sdbus::registerMethod("Wakes").implementedAs([&alarms] { return alarms.wakes(); }),
          sdbus::registerSignal("Changed")
      )
      .forInterface(kInterface);
  alarms.addChangeCallback([this, alive = std::weak_ptr<int>(m_alive)] {
    if (!alive.expired()) {
      m_object->emitSignal("Changed").onInterface(kInterface);
    }
  });
}
