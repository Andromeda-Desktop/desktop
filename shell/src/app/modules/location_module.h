#pragma once

#include "app/service_host.h"
#include "system/location_agent.h"
#include "system/location_service.h"
#include "system/weather_service.h"

#include <memory>

class ConfigService;
class HttpClient;
class SessionBus;
class SystemBus;

// Where the computer is, and the weather there. Both services exist from construction; start loads them and looks for
// GeoClue on the system bus of that moment, which may be none. The session is GeoClue's agent from then on.
class LocationModule final : public ServiceModule {
public:
  LocationModule(ConfigService& config, HttpClient& http, const std::unique_ptr<SystemBus>& systemBus,
                 const std::unique_ptr<SessionBus>& sessionBus);

  [[nodiscard]] std::string_view name() const override { return "location"; }
  void start(const Config& config) override;

  [[nodiscard]] LocationService& location() noexcept { return m_location; }
  [[nodiscard]] WeatherService& weather() noexcept { return m_weather; }

private:
  const std::unique_ptr<SystemBus>& m_systemBus;
  const std::unique_ptr<SessionBus>& m_sessionBus;
  std::unique_ptr<LocationAgent> m_agent;
  LocationService m_location;
  WeatherService m_weather;
};
