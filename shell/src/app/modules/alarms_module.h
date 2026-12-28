#pragma once

#include "alarm/alarm_service.h"
#include "app/service_host.h"
#include "countdown/countdown_service.h"

#include <functional>
#include <memory>

class AlarmBusService;
class AlarmWake;
class ConfigService;
class LogindService;
class NotificationManager;
class SessionBus;
class SystemBus;

// The user's timers and alarms, their bus object and the clock that wakes the computer for them. Both services exist
// from construction; start loads them.
class AlarmsModule final : public ServiceModule {
public:
  struct Hooks {
    // Runs on a timer change before timersChanged: the screen goes on before the computer may sleep.
    std::function<void()> lightScreen;
    CountdownService::Hooks countdown;
    std::function<void()> timersChanged;
    AlarmService::Hooks alarm;
    // Runs before the wake time is told, then alarmsSettled.
    std::function<void()> alarmsChanged;
    std::function<void()> alarmsSettled;
  };

  AlarmsModule(ConfigService& config, NotificationManager& notifications, Hooks hooks);
  ~AlarmsModule() override;

  [[nodiscard]] std::string_view name() const override { return "alarms"; }
  void start(const Config& config) override;
  void stop() override;

  [[nodiscard]] CountdownService& countdowns() noexcept { return m_countdowns; }
  [[nodiscard]] AlarmService& alarms() noexcept { return m_alarms; }

  // Puts org.andromeda.Alarms1 on the bus, on the name that Shell1 owns. Throws when that fails.
  void publish(SessionBus& bus);
  // Throws when System1 cannot be reached; the logind service must outlive the module's stop.
  void wakeThrough(SystemBus& bus, LogindService& logind);
  // Tells the next alarm to what wakes the computer for it.
  void followWake();

private:
  Hooks m_hooks;
  CountdownService m_countdowns;
  AlarmService m_alarms;
  std::unique_ptr<AlarmBusService> m_busService;
  std::unique_ptr<AlarmWake> m_wake;
};
