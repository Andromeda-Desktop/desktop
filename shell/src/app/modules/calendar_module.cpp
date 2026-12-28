#include "app/modules/calendar_module.h"

#include "config/config_types.h"
#include "control_center/control_center_settings.h"
#include "dbus/andromeda/calendar_bus_service.h"
#include "system/weather_service.h"

#include <utility>

CalendarModule::CalendarModule(
    ConfigService& config, HttpClient& http, security::SecretStore& secretStore,
    security::StorageKeyProvider& storageKeys, DirectoryWatcher& dirs, NotificationManager& notifications, Hooks hooks
)
    : m_hooks(std::move(hooks)), m_service(config, http, secretStore, storageKeys, dirs, &notifications),
      m_reminders(config, notifications) {}

bool CalendarModule::reads(const ConfigChangeSet& change) const { return change.changed<CalendarConfig>(); }

void CalendarModule::start(const Config& /*config*/) {
  // Registered before initialize() so the first sync is not missed.
  (void)m_service.addChangeCallback([this] { m_hooks.snapshot(m_service.snapshot()); });
  m_service.initialize();
  m_hooks.snapshot(m_service.snapshot());

  // Load the persisted fired set before the first evaluation, or a restart would re-notify.
  m_reminders.initialize();
  (void)m_service.addChangeCallback([this] { m_reminders.onSnapshotChanged(m_service.snapshot()); });
  // initialize() already loaded the encrypted cache, so the snapshot can be valid before the first
  // network sync; seed from it so missed reminders fire at startup rather than after a refresh.
  m_reminders.onSnapshotChanged(m_service.snapshot());
}

void CalendarModule::reload(const Config& /*config*/) { m_reminders.onConfigReload(); }

CalendarBusModule::CalendarBusModule(
    SessionBus& bus, CalendarService& calendars, WeatherService& weather, ConfigService& config
)
    : m_weather(weather), m_service(std::make_unique<CalendarBusService>(bus, calendars, weather, config)) {}

CalendarBusModule::~CalendarBusModule() = default;

// The Nepali calendar switch is one of the control center's.
bool CalendarBusModule::reads(const ConfigChangeSet& change) const { return change.changed<ControlCenterConfig>(); }

void CalendarBusModule::start(const Config& /*config*/) {
  m_weather.addChangeCallback([this] {
    if (m_service != nullptr) {
      m_service->changed();
    }
  });
}

void CalendarBusModule::stop() { m_service.reset(); }

void CalendarBusModule::reload(const Config& /*config*/) { m_service->changed(); }
