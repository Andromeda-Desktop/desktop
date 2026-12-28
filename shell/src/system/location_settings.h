#pragma once

#include <string>

struct Config;

// [location]
struct LocationConfig {
  // Single source of truth for "where am I". Resolution priority:
  //   auto_locate (GeoClue) -> address (geocoded).
  // When customSchedule is true, explicit sunset/sunrise times override coordinates.
  // Consumed by the weather service, night light, and theme auto mode.
  bool autoLocate = false;     // resolve coordinates from GeoClue
  std::string address;         // geocoded when auto_locate is off and this is non-empty
  bool customSchedule = false; // when true, use sunset/sunrise times instead of coordinates
  std::string sunset;          // HH:MM night start, used only when customSchedule is true
  std::string sunrise;         // HH:MM day start, used only when customSchedule is true

  bool operator==(const LocationConfig&) const = default;
};

// The [location] settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const LocationConfig& locationSettings(const Config& config);
