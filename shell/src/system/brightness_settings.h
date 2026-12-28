#pragma once

#include "config/enum_option.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

struct Config;

// [brightness]
enum class BrightnessBackendPreference : std::uint8_t {
  Auto = 0,
  None = 1,
  Backlight = 2,
  Ddcutil = 3,
};

constexpr EnumOption<BrightnessBackendPreference> kBrightnessBackendPreferences[] = {
    {BrightnessBackendPreference::Auto, "auto", ""},
    {BrightnessBackendPreference::None, "none", ""},
    {BrightnessBackendPreference::Backlight, "backlight", ""},
    {BrightnessBackendPreference::Ddcutil, "ddcutil", ""},
};

struct BrightnessMonitorOverride {
  std::string match;
  std::optional<BrightnessBackendPreference> backend;
  std::optional<std::string> backlightDevice; // sysfs device name or path, e.g. "intel_backlight"
  std::optional<std::int32_t> ddcBus;         // DDC bus number, e.g. 6 for i2c-6
  std::optional<float> scheduledDay;          // 0..1, wins over BrightnessConfig::scheduledDay
  std::optional<float> scheduledNight;        // 0..1, wins over BrightnessConfig::scheduledNight

  bool operator==(const BrightnessMonitorOverride&) const = default;
};

struct BrightnessConfig {
  bool enableDdcutil = false;
  bool syncBrightnessOfAllMonitors = false;
  std::vector<std::string> ddcutilIgnoreMmids;
  std::vector<BrightnessMonitorOverride> monitorOverrides;
  float minimumBrightness = 0.0F;
  bool automatic = true; // built-in panels follow the ambient light sensor
  // Fades each display to its day or night level over 30 min after sunrise and sunset ([location] schedule).
  bool scheduled = false;
  float scheduledDay = 1.0F;
  float scheduledNight = 0.5F;

  bool operator==(const BrightnessConfig&) const = default;
};

// The [brightness] settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const BrightnessConfig& brightnessSettings(const Config& config);
