#include "app/modules/power_modules.h"

#include "alerts/battery_settings.h"
#include "config/config_service.h"
#include "core/log.h"
#include "ipc/ipc_events.h"

#include <exception>

namespace {

  constexpr Logger kLog("app");

} // namespace

PowerProfilesModule::PowerProfilesModule(SystemBus& bus, Hooks hooks) : m_bus(bus), m_hooks(std::move(hooks)) {}

void PowerProfilesModule::start(const Config& /*config*/) {
  try {
    m_service = std::make_unique<PowerProfilesService>(m_bus);
    m_service->setChangeCallback(
        [changed = m_hooks.changed](const PowerProfilesState& state, PowerProfilesChangeOrigin origin) {
          ipc_events::powerProfile(state);
          if (changed) {
            changed(state, origin);
          }
        }
    );
    m_hooks.started(*m_service);
    if (m_service->hasStateSnapshot() && !m_service->activeProfile().empty()) {
      kLog.info("power profiles active profile: {}", m_service->activeProfile());
    } else if (!m_service->hasStateSnapshot()) {
      kLog.info("power profiles service active (state loading asynchronously)");
    } else {
      kLog.info("power profiles service active");
    }
  } catch (const std::exception& e) {
    kLog.warn("power profiles disabled: {}", e.what());
    m_service.reset();
  }
}

UPowerModule::UPowerModule(
    SystemBus& bus, ConfigService& config, const PowerProfilesModule& profiles, Hooks hooks
)
    : m_bus(bus), m_config(config), m_profiles(profiles), m_hooks(std::move(hooks)) {}

bool UPowerModule::reads(const ConfigChangeSet& change) const { return change.changed<BatteryConfig>(); }

void UPowerModule::start(const Config& /*config*/) {
  try {
    m_service = std::make_unique<UPowerService>(m_bus);
    m_service->setChangeCallback([this](const UPowerChange& change) {
      if (change.origin == UPowerService::ChangeOrigin::Initial) {
        m_hooks.started(*m_service);
        return;
      }
      m_hooks.changed(change);
    });
  } catch (const std::exception& e) {
    kLog.warn("upower disabled: {}", e.what());
    m_service.reset();
  }
}

void UPowerModule::reload(const Config& /*config*/) {
  if (m_service != nullptr) {
    m_profileAppliedOnBattery.reset();
    applySourceProfile();
    m_hooks.batteryChanged();
  }
}

void UPowerModule::applySourceProfile() {
  if (m_service == nullptr) {
    return;
  }
  const UPowerState& power = m_service->state();
  const bool onBattery = power.onBattery;
  m_hooks.onBattery(onBattery);
  if (m_profileAppliedOnBattery == onBattery) {
    return;
  }
  const bool sourceChanged = m_profileAppliedOnBattery.has_value();
  m_profileAppliedOnBattery = onBattery;
  if (sourceChanged && power.isPresent) {
    m_hooks.sourceSwitched(power);
  }
  PowerProfilesService* profiles = m_profiles.service();
  if (profiles == nullptr) {
    return;
  }
  const BatteryConfig& battery = batterySettings(m_config.config());
  const std::string& profile = onBattery ? battery.profileOnBattery : battery.profileOnAc;
  kLog.info("power source {}: holding profile {}", onBattery ? "battery" : "ac", profile.empty() ? "(none)" : profile);
  profiles->holdProfile(profile, onBattery ? "battery.profile_on_battery" : "battery.profile_on_ac");
}
