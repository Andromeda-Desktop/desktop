#pragma once

#include "app/service_host.h"
#include "system/location_service.h"
#include "system/weather_service.h"

#include <memory>

class ConfigService;
class HttpClient;
class SystemBus;

// Where the computer is, and the weather there. Both services exist from construction; start loads them and looks for
// GeoClue on the system bus of that moment, which may be none.
class LocationModule final : public ServiceModule {
public:
  LocationModule(ConfigService& config, HttpClient& http, const std::unique_ptr<SystemBus>& systemBus);

  [[nodiscard]] std::string_view name() const override { return "location"; }
  void start(const Config& config) override;

  [[nodiscard]] LocationService& location() noexcept { return m_location; }
  [[nodiscard]] WeatherService& weather() noexcept { return m_weather; }

private:
  const std::unique_ptr<SystemBus>& m_systemBus;
  LocationService m_location;
  WeatherService m_weather;
};
