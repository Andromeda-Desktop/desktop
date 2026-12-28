#pragma once

#include <string>

struct Config;

// [weather]
struct WeatherConfig {
  bool enabled = true;
  std::string unit = "metric";

  bool operator==(const WeatherConfig&) const = default;
};

// The [weather] settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const WeatherConfig& weatherSettings(const Config& config);
