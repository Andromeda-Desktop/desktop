#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct Config;

struct BatteryDeviceWarningThreshold {
  std::string selector;
  // 0 disables the low-battery warning notification and widget warning state for this device.
  std::int32_t warningThreshold = 10;

  bool operator==(const BatteryDeviceWarningThreshold&) const = default;
};

// [battery]
struct BatteryConfig {
  // 0 disables the low-battery warning notification and widget warning state by default.
  std::int32_t warningThreshold = 10;
  std::vector<BatteryDeviceWarningThreshold> deviceThresholds;
  // power-profiles-daemon profile applied when the machine switches to AC or battery; empty leaves it alone.
  std::string profileOnAc;
  std::string profileOnBattery;

  bool operator==(const BatteryConfig&) const = default;
};

// The battery settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const BatteryConfig& batterySettings(const Config& config);
