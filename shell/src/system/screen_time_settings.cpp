#include "system/screen_time_settings.h"

#include "config/config_types.h"
#include "config/feature_settings.h"

using namespace andromeda::config::schema;

bool screenTimeEnabled(const Config& config) { return config.shell.features.get<ScreenTimeSettings>().enabled; }

const andromeda::config::FeatureSettings& screenTimeFeatureSettings() {
  static const Schema<ScreenTimeSettings> schema = {
      field(
          &ScreenTimeSettings::enabled, "screen_time_enabled",
          RowSpec{
              .section = "system",
              .group = "screen-time",
              .label = "shell.screen-time-enabled",
              .tags = "screen time usage tracking control center",
          }
      ),
  };
  static const andromeda::config::FeatureSettings feature =
      andromeda::config::declareKeys<ScreenTimeSettings>("shell", "screen-time", schema);
  return feature;
}
