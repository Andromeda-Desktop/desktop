#pragma once

struct Config;
namespace andromeda::config {
  struct FeatureSettings;
}

// `automount_drives` of [shell].
struct AutomountSettings {
  bool drives = true;

  bool operator==(const AutomountSettings&) const = default;
};

[[nodiscard]] bool automountDrives(const Config& config);
[[nodiscard]] const andromeda::config::FeatureSettings& automountFeatureSettings();
