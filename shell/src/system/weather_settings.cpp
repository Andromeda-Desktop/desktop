#include "system/weather_settings.h"

#include "config/config_types.h"
#include "system/weather_settings_schema.h"

using namespace andromeda::config::schema;

const WeatherConfig& weatherSettings(const Config& config) { return config.features.get<WeatherConfig>(); }

const Schema<WeatherConfig>& weatherSettingsSchema() {
  static const Schema<WeatherConfig> s = {
      field(
          &WeatherConfig::enabled, "enabled",
          RowSpec{.section = "location", .group = "weather", .label = "services.weather", .tags = "forecast"}
      ),
      field(
          &WeatherConfig::unit, "unit",
          RowSpec{
              .kind = RowSpec::Kind::Select,
              .section = "location",
              .group = "weather",
              .label = "services.weather-unit",
              .tags = "temperature",
              .segmented = true,
              .choices = {
                  {"metric", "settings.options.weather.unit.metric"},
                  {"imperial", "settings.options.weather.unit.imperial"}
              },
          }
      ),
  };
  return s;
}

const andromeda::config::FeatureSettings& weatherFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = andromeda::config::declareSettings<WeatherConfig>(
      andromeda::config::RootPlace::AfterStore, "weather", weatherSettingsSchema()
  );
  return feature;
}
