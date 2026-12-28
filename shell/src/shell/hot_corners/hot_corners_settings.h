#pragma once

#include <cstdint>
#include <string>

struct Config;

// [hot_corners]
struct HotCornersConfig {
  bool enabled = false;
  // Hold time in the corner before the action runs. 0 = trigger immediately on enter.
  std::int32_t delayMs = 0;

  struct Corner {
    std::string action = "none";
    std::string command;
    bool operator==(const Corner&) const = default;
  };

  Corner topLeft;
  Corner topRight;
  Corner bottomLeft;
  Corner bottomRight;

  bool operator==(const HotCornersConfig&) const = default;
};

// The hot corner settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const HotCornersConfig& hotCornersSettings(const Config& config);
