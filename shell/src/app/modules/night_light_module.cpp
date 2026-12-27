#include "app/modules/night_light_module.h"

#include "config/config_service.h"
#include "system/location_service.h"

#include <utility>

NightLightModule::NightLightModule(
    ShellWaylandConnection& wayland, ConfigService& config, const LocationService& location, Hooks hooks
)
    : m_config(config), m_location(location), m_hooks(std::move(hooks)), m_service(wayland) {}

// Automatic brightness decides with night light whether the sensor is followed.
bool NightLightModule::reads(const ConfigChangeSet& change) const {
  return change.nightlight || change.location || change.brightness;
}

void NightLightModule::start(const Config& config) {
  m_service.setLocationResolving(m_location.resolving());
  m_service.reload(config.nightlight, config.location);
  m_service.setModeWriter([this](bool enabled, bool force) {
    (void)m_config.setOverrides({{{"nightlight", "enabled"}, enabled}, {{"nightlight", "force"}, force}});
  });
  m_service.setChangeCallback(m_hooks.changed);
  m_service.setStateFeedbackCallback(m_hooks.feedback);
}

void NightLightModule::reload(const Config& config) {
  m_service.reload(config.nightlight, config.location);
  m_hooks.reloaded();
}
