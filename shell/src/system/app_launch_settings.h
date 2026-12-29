#pragma once

struct Config;
namespace andromeda::config {
  struct FeatureSettings;
}

// `launch_apps_as_systemd_services` of [shell].
struct AppLaunchSettings {
  bool asSystemdServices = true;

  bool operator==(const AppLaunchSettings&) const = default;
};

[[nodiscard]] bool launchAppsAsSystemdServices(const Config& config);
[[nodiscard]] const andromeda::config::FeatureSettings& appLaunchFeatureSettings();
