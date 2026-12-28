#pragma once

#include "app/service_host.h"
#include "calendar/calendar_reminder_monitor.h"
#include "calendar/calendar_service.h"

#include <functional>
#include <memory>

class CalendarBusService;
class ConfigService;
class DirectoryWatcher;
class HttpClient;
class NotificationManager;
class SessionBus;
class WeatherService;

// The calendar accounts and the reminders for their events. Both exist from construction; start loads them.
class CalendarModule final : public ServiceModule {
public:
  struct Hooks {
    // The snapshot changed; also once when the cache has loaded.
    std::function<void(const CalendarSnapshot&)> snapshot;
  };

  CalendarModule(
      ConfigService& config, HttpClient& http, security::SecretStore& secretStore,
      security::StorageKeyProvider& storageKeys, DirectoryWatcher& dirs, NotificationManager& notifications, Hooks hooks
  );

  [[nodiscard]] std::string_view name() const override { return "calendar"; }
  [[nodiscard]] bool reads(const ConfigChangeSet& change) const override;
  void start(const Config& config) override;
  void reload(const Config& config) override;

  [[nodiscard]] CalendarService& service() noexcept { return m_service; }
  [[nodiscard]] CalendarReminderMonitor& reminders() noexcept { return m_reminders; }

private:
  Hooks m_hooks;
  CalendarService m_service;
  CalendarReminderMonitor m_reminders;
};

// org.andromeda.Calendar1, on the name that Shell1 owns. Construction puts it on the bus and throws when that fails.
class CalendarBusModule final : public ServiceModule {
public:
  CalendarBusModule(SessionBus& bus, CalendarService& calendars, WeatherService& weather, ConfigService& config);
  ~CalendarBusModule() override;

  [[nodiscard]] std::string_view name() const override { return "calendar-bus"; }
  [[nodiscard]] std::vector<std::string_view> needs() const override { return {"calendar", "location"}; }
  [[nodiscard]] bool reads(const ConfigChangeSet& change) const override;
  void start(const Config& config) override;
  void stop() override;
  void reload(const Config& config) override;

private:
  WeatherService& m_weather;
  std::unique_ptr<CalendarBusService> m_service;
};
