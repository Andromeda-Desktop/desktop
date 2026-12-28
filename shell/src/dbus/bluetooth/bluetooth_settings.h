#pragma once

struct Config;

// [bluetooth]
struct BluetoothConfig {
  // Connect paired, trusted devices when Bluetooth turns on, at startup, and after resume.
  bool connectWhenEnabled = false;
  // Show a notification when a Bluetooth device connects or disconnects.
  bool connectionNotifications = true;

  bool operator==(const BluetoothConfig&) const = default;
};

// The Bluetooth settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const BluetoothConfig& bluetoothSettings(const Config& config);
