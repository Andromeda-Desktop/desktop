#pragma once

#include <cstdint>

struct Config;

// [system]
struct SystemConfig {
  // The background-service warning (Activity): windowless units over these limits notify once.
  struct BackgroundConfig {
    bool warn = true;
    std::int32_t memoryMb = 1024;
    std::int32_t minUptimeMinutes = 30;
    bool operator==(const BackgroundConfig&) const = default;
  };
  BackgroundConfig background;

  bool operator==(const SystemConfig&) const = default;
};

// The system settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const SystemConfig& systemSettings(const Config& config);
