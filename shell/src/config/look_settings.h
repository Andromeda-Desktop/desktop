#pragma once

struct Config;
namespace andromeda::config {
  struct FeatureSettings;
}

// The shape of the shell's surfaces: `corner_radius_scale`, `borders` and `settings_window_translucent` of [shell].
struct LookSettings {
  float cornerRadiusScale = 1.0F;
  bool borders = true;
  bool settingsWindowTranslucent = true;

  bool operator==(const LookSettings&) const = default;
};

// The settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const LookSettings& lookSettings(const Config& config);
[[nodiscard]] const andromeda::config::FeatureSettings& lookFeatureSettings();
