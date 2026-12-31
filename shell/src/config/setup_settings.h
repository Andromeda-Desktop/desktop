#pragma once

struct Config;
namespace andromeda::config {
  struct FeatureSettings;
}

// `setup_wizard_enabled` of [shell].
struct SetupSettings {
  bool wizardEnabled = true;

  bool operator==(const SetupSettings&) const = default;
};

// The settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const SetupSettings& setupSettings(const Config& config);
[[nodiscard]] const andromeda::config::FeatureSettings& setupFeatureSettings();
