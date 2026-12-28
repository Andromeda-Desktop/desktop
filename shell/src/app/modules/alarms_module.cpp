#include "app/modules/alarms_module.h"

#include "alarm/alarm_wake.h"
#include "config/config_types.h"
#include "dbus/andromeda/alarm_bus_service.h"

#include <utility>

AlarmsModule::AlarmsModule(ConfigService& config, NotificationManager& notifications, Hooks hooks)
    : m_hooks(std::move(hooks)), m_countdowns(config, notifications), m_alarms(config, notifications) {}

AlarmsModule::~AlarmsModule() = default;

void AlarmsModule::start(const Config& /*config*/) {
  m_countdowns.addChangeCallback(m_hooks.lightScreen);
  m_countdowns.initialize(m_hooks.countdown);
  m_countdowns.addChangeCallback(m_hooks.timersChanged);
  m_alarms.initialize(m_hooks.alarm);
  m_alarms.addChangeCallback([this] {
    m_hooks.alarmsChanged();
    followWake();
    m_hooks.alarmsSettled();
  });
  followWake();
}

void AlarmsModule::stop() {
  m_busService.reset();
  m_wake.reset();
}

void AlarmsModule::publish(SessionBus& bus) { m_busService = std::make_unique<AlarmBusService>(bus, m_alarms); }

void AlarmsModule::wakeThrough(SystemBus& bus, LogindService& logind) {
  m_wake = std::make_unique<AlarmWake>(bus, logind, [this](bool can) { m_alarms.setCanWake(can); });
}

void AlarmsModule::followWake() {
  if (m_wake != nullptr) {
    m_wake->follow(m_alarms.wakeTime(), m_alarms.needsAwake());
  }
}
