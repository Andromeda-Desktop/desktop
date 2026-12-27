#pragma once

#include "core/timer_manager.h"

#include <chrono>
#include <functional>
#include <memory>

namespace sdbus {
  class IProxy;
}
class SystemBus;

// Ambient light in lux and colour temperature in kelvin (0 without a colour channel) from System1 (org.andromeda.System1.Sensors.ReadLight), sampled every 3 s, backing off to 15 s
// while the light stays steady.
class AmbientLightService {
public:
  using ReadingCallback = std::function<void(double lux, int kelvin)>;

  // `onNoSensor` runs when System1 first says that there is no sensor.
  AmbientLightService(SystemBus& bus, ReadingCallback onReading, std::function<void()> onNoSensor = {});
  ~AmbientLightService();

  AmbientLightService(const AmbientLightService&) = delete;
  AmbientLightService& operator=(const AmbientLightService&) = delete;

  // Paused: no sampling; resuming samples at once.
  void setPaused(bool paused);
  // System1 answered that there is no sensor to read.
  [[nodiscard]] bool noSensor() const noexcept { return m_noSensor; }

private:
  void sample();
  void onReading(double lux, int kelvin);

  std::unique_ptr<sdbus::IProxy> m_proxy;
  ReadingCallback m_onReading;
  std::function<void()> m_onNoSensor;
  Timer m_nextSample;
  bool m_paused = false;
  bool m_readFailed = false;
  bool m_noSensor = false;
  double m_lastLux = -1.0;
  std::chrono::seconds m_interval{3};
  std::shared_ptr<int> m_lifetimeToken = std::make_shared<int>(0);
};

// Which System1 sensors exist (Sensors.HasLight, HasPresence), read once; false until the reply or without System1.
class SensorAvailability {
public:
  SensorAvailability(SystemBus& bus, std::function<void()> onChanged);
  ~SensorAvailability();

  SensorAvailability(const SensorAvailability&) = delete;
  SensorAvailability& operator=(const SensorAvailability&) = delete;

  [[nodiscard]] bool light() const noexcept { return m_light; }
  [[nodiscard]] bool presence() const noexcept { return m_presence; }

private:
  std::unique_ptr<sdbus::IProxy> m_proxy;
  bool m_light = false;
  bool m_presence = false;
  std::shared_ptr<int> m_lifetimeToken = std::make_shared<int>(0);
};
