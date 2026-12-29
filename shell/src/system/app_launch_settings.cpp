#include "system/app_launch_settings.h"

#include "config/config_types.h"
#include "config/feature_settings.h"

using namespace andromeda::config::schema;

bool launchAppsAsSystemdServices(const Config& config) {
  return config.shell.features.get<AppLaunchSettings>().asSystemdServices;
}

const andromeda::config::FeatureSettings& appLaunchFeatureSettings() {
  static const Schema<AppLaunchSettings> schema = {
      field(&AppLaunchSettings::asSystemdServices, "launch_apps_as_systemd_services"),
  };
  static const andromeda::config::FeatureSettings feature =
      andromeda::config::declareKeys<AppLaunchSettings>("shell", "app-launch", schema);
  return feature;
}
