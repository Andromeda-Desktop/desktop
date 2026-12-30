#include "alerts/battery_warning_monitor.h"
#include "config/config_types.h"
#include "dbus/upower/upower_service.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

namespace {
  UPowerDeviceInfo laptopBattery(const char* path) {
    UPowerDeviceInfo info;
    info.path = path;
    info.type = UPowerDeviceType::Battery;
    info.powerSupply = true;
    return info;
  }

} // namespace

TEST_MAIN(battery_warning_threshold) {
  BatteryConfig config; // warning_threshold defaults to 10; deviceThresholds empty

  const UPowerDeviceInfo systemBattery = laptopBattery("/org/freedesktop/UPower/devices/battery_BAT0");
  const UPowerDeviceInfo secondBattery = laptopBattery("/org/freedesktop/UPower/devices/battery_BAT1");

  // The system laptop battery keeps the global threshold on the combined charge.
  TEST_CHECK(batteryWarningThresholdForDevice(config, systemBattery, &systemBattery) == config.warningThreshold);

  // A second laptop pack stays silent on its own; an explicit entry warns it at its own percent.
  TEST_CHECK(batteryWarningThresholdForDevice(config, secondBattery, &systemBattery) == 0);
  BatteryConfig withSecondEntry;
  withSecondEntry.deviceThresholds.push_back({secondBattery.path, 15});
  TEST_CHECK(batteryWarningThresholdForDevice(withSecondEntry, secondBattery, &systemBattery) == 15);

  // No system battery pointer: a laptop pack resolves to entry-or-0, never the global threshold.
  TEST_CHECK(batteryWarningThresholdForDevice(config, secondBattery, nullptr) == 0);

  // Low is this computer's own battery down to its warning level; the default level while warnings are off.
  UPowerState battery{.percentage = 11.0, .state = BatteryState::Discharging, .isPresent = true, .onBattery = true, .powerSupply = true};
  TEST_CHECK(!runsOnLowBattery(config, battery));
  battery.percentage = 10.0;
  TEST_CHECK(runsOnLowBattery(config, battery));
  BatteryConfig silent;
  silent.warningThreshold = 0;
  TEST_CHECK(runsOnLowBattery(silent, battery));
  battery.onBattery = false;
  TEST_CHECK(battery.pluggedIn() && !runsOnLowBattery(config, battery));
  TEST_CHECK(!runsOnLowBattery(config, UPowerState{}));

  return 0;
}
