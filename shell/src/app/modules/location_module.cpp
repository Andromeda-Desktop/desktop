#include "app/modules/location_module.h"

#include "config/config_types.h"
#include "dbus/system_bus.h"

LocationModule::LocationModule(ConfigService& config, HttpClient& http, const std::unique_ptr<SystemBus>& systemBus)
    : m_systemBus(systemBus), m_location(config, http), m_weather(config, http) {}

void LocationModule::start(const Config& /*config*/) {
  m_location.setSystemBus(m_systemBus.get());
  m_location.initialize();
  m_weather.initialize();
}
