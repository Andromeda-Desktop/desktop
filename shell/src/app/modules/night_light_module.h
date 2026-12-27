#pragma once

#include "app/service_host.h"
#include "system/gamma_service.h"

#include <functional>

class ConfigService;
class LocationService;
class ShellWaylandConnection;

// Night light and the gamma of the displays.
class NightLightModule final : public ServiceModule {
public:
  struct Hooks {
    std::function<void()> changed;
    // A switch of the mode that the user made.
    std::function<void()> feedback;
    // Runs after a reload, also one of the [brightness] section alone.
    std::function<void()> reloaded;
  };

  NightLightModule(ShellWaylandConnection& wayland, ConfigService& config, const LocationService& location, Hooks hooks);

  [[nodiscard]] std::string_view name() const override { return "night-light"; }
  [[nodiscard]] bool reads(const ConfigChangeSet& change) const override;
  void start(const Config& config) override;
  void reload(const Config& config) override;

  [[nodiscard]] GammaService& service() noexcept { return m_service; }

private:
  ConfigService& m_config;
  const LocationService& m_location;
  Hooks m_hooks;
  GammaService m_service;
};
