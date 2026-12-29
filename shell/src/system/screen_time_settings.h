#pragma once

struct Config;
namespace andromeda::config {
  struct FeatureSettings;
}

// `screen_time_enabled` of [shell]: per-app tracking and its page in Control Center.
struct ScreenTimeSettings {
  bool enabled = false;

  bool operator==(const ScreenTimeSettings&) const = default;
};

[[nodiscard]] bool screenTimeEnabled(const Config& config);
[[nodiscard]] const andromeda::config::FeatureSettings& screenTimeFeatureSettings();
