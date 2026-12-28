#pragma once

#include <cstdint>

struct Config;

// [nightlight]
struct NightLightConfig {
  // Day temperature must be higher than night temperature by at least this much.
  static constexpr std::int32_t kTemperatureMin = 1000;
  static constexpr std::int32_t kTemperatureMax = 10000;
  static constexpr std::int32_t kTemperatureGap = 100;

  bool enabled = false;
  bool force = false;
  std::int32_t dayTemperature = 6500;
  std::int32_t nightTemperature = 4000;
  bool adaptive = true; // the white point follows the ambient colour temperature; works with night light off

  bool operator==(const NightLightConfig&) const = default;
};

// The [nightlight] settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const NightLightConfig& nightLightSettings(const Config& config);
