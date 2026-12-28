#pragma once

struct Config;

// [osd]
struct OsdConfig {
  bool enabled = true; // master gate for all OSD popups

  bool operator==(const OsdConfig&) const = default;
};

// The OSD settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const OsdConfig& osdSettings(const Config& config);
