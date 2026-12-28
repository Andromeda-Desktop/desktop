#include "app/modules/bluetooth_module.h"

#include "config/config_types.h"
#include "core/log.h"
#include "dbus/bluetooth/bluetooth_settings.h"
#include "ipc/ipc_events.h"

#include <exception>

namespace {

  constexpr Logger kLog("app");

} // namespace

BluetoothModule::BluetoothModule(SystemBus& bus, const UPowerModule& upower, Hooks hooks)
    : m_bus(bus), m_upower(upower), m_hooks(std::move(hooks)) {}

bool BluetoothModule::reads(const ConfigChangeSet& change) const { return change.changed<BluetoothConfig>(); }

void BluetoothModule::start(const Config& config) {
  try {
    m_service = std::make_unique<BluetoothService>(m_bus, m_upower.service());
    m_service->setConnectWhenEnabled(bluetoothSettings(config).connectWhenEnabled);
    m_service->setConnectionNotifications(bluetoothSettings(config).connectionNotifications);
    m_service->setStateCallback(
        [changed = m_hooks.stateChanged](const BluetoothState& state, BluetoothStateChangeOrigin origin) {
          ipc_events::bluetooth(state);
          if (changed) {
            changed(state, origin);
          }
        }
    );
    m_service->setDevicesCallback(m_hooks.devicesChanged);
    m_hooks.started(*m_service);
    kLog.info("bluetooth service active");
  } catch (const std::exception& e) {
    kLog.warn("bluetooth service disabled: {}", e.what());
    m_service.reset();
  }

  if (m_service != nullptr) {
    try {
      m_agent = std::make_unique<BluetoothAgent>(m_bus);
      m_agent->setRequestCallback(m_hooks.pairingRequest);
    } catch (const std::exception& e) {
      kLog.warn("bluetooth agent disabled: {}", e.what());
      m_agent.reset();
    }
  }
}

void BluetoothModule::stop() {
  m_agent.reset();
  m_service.reset();
}

void BluetoothModule::reload(const Config& config) {
  if (m_service != nullptr) {
    m_service->setConnectWhenEnabled(bluetoothSettings(config).connectWhenEnabled);
    m_service->setConnectionNotifications(bluetoothSettings(config).connectionNotifications);
  }
}
