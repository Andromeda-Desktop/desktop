#include "app/modules/location_module.h"

#include "config/config_types.h"
#include "dbus/session_bus.h"
#include "dbus/system_bus.h"

LocationModule::LocationModule(ConfigService& config, HttpClient& http, const std::unique_ptr<SystemBus>& systemBus,
                               const std::unique_ptr<SessionBus>& sessionBus)
    : m_systemBus(systemBus), m_sessionBus(sessionBus), m_location(config, http), m_weather(config, http) {}

void LocationModule::start(const Config& /*config*/) {
  if (m_systemBus != nullptr) {
    m_agent = std::make_unique<LocationAgent>(m_systemBus->connection(), m_sessionBus.get());
  }
  m_location.setSystemBus(m_systemBus.get());
  m_location.initialize();
  m_weather.initialize();
}
