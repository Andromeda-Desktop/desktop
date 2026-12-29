#include "app/modules/screen_time_module.h"

#include "config/config_types.h"
#include "system/screen_time_settings.h"

#include <tuple>
#include <utility>

ScreenTimeModule::ScreenTimeModule(CompositorPlatform& platform, std::function<void()> changed)
    : m_platform(platform), m_changed(std::move(changed)) {}

bool ScreenTimeModule::reads(const ConfigChangeSet& change) const {
  return change.changed<ScreenTimeSettings>();
}

void ScreenTimeModule::start(const Config& config) {
  m_service.initialize(&m_platform);
  m_service.setEnabled(screenTimeEnabled(config));
  m_service.setChangeCallback(m_changed);
}

void ScreenTimeModule::reload(const Config& config) { m_service.setEnabled(screenTimeEnabled(config)); }
