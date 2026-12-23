#pragma once

#include "config/config_types.h"

#include <string>
#include <string_view>
#include <unordered_map>

class NotificationManager;
class UPowerService;
struct UPowerDeviceInfo;
struct UPowerState;

[[nodiscard]] int batteryWarningThresholdForDevice(
    const BatteryConfig& config, const UPowerDeviceInfo& device, const UPowerDeviceInfo* systemBattery = nullptr
);
[[nodiscard]] int
batteryWarningThresholdForSelector(const BatteryConfig& config, const UPowerService* upower, std::string_view selector);
// The system battery drains at or below its warning threshold (0 = warnings off): the lock screen says so for as long as
// that holds, where the monitor notifies once per level.
[[nodiscard]] bool systemBatteryLow(const BatteryConfig& config, const UPowerState& state);

class BatteryWarningMonitor {
public:
  // firedLevel is the percentage of the deepest alert level already notified this discharge cycle;
  // kNoLevel means none fired yet (so the next evaluate fires whatever level the battery is in).
  static constexpr int kNoLevel = 101;

  // Level-triggered: re-evaluates live battery levels and fires escalating low-battery
  // notifications. Safe to call at startup, on UPower changes, and on config reload — the
  // per-device fired-level bookkeeping keeps each level to a single notification per discharge cycle.
  void evaluate(const BatteryConfig& config, const UPowerService& upower, NotificationManager& notifications);
  // System1's battery.critical rule alerts for the system battery's critical tier; the monitor then skips that tier.
  void setSystemCriticalAlertOwned(bool owned) noexcept { m_systemCriticalOwned = owned; }

private:
  struct DeviceWarningState {
    int firedLevel = kNoLevel;
  };

  std::unordered_map<std::string, DeviceWarningState> m_devices;
  bool m_systemCriticalOwned = false;
};
