#include "system/location_settings.h"

#include "config/config_types.h"
#include "system/location_settings_schema.h"

using namespace andromeda::config::schema;

const LocationConfig& locationSettings(const Config& config) { return config.features.get<LocationConfig>(); }

const Schema<LocationConfig>& locationSettingsSchema() {
  static const Schema<LocationConfig> s = {
      field(
          &LocationConfig::autoLocate, "auto_locate",
          RowSpec{
              .section = "location",
              .group = "location",
              .label = "services.location-auto-locate",
              .tags = "location ip geolocate gps coordinate",
          }
      ),
      field(
          &LocationConfig::address, "address",
          RowSpec{
              .kind = RowSpec::Kind::Text,
              .section = "location",
              .group = "location",
              .label = "services.location-address",
              .tags = "location address city geocode",
              .placeholderKey = "settings.schema.services.location-address.placeholder",
          }
      ),
      field(
          &LocationConfig::customSchedule, "custom_schedule",
          RowSpec{
              .section = "location",
              .group = "location",
              .label = "services.custom-schedule",
              .tags = "schedule custom time sunrise sunset",
          }
      ),
      field(
          &LocationConfig::sunset, "sunset",
          RowSpec{
              .kind = RowSpec::Kind::Text,
              .section = "location",
              .group = "location",
              .label = "services.sunset",
              .tags = "time schedule sunset",
              .placeholder = "20:30",
          }
      ),
      field(
          &LocationConfig::sunrise, "sunrise",
          RowSpec{
              .kind = RowSpec::Kind::Text,
              .section = "location",
              .group = "location",
              .label = "services.sunrise",
              .tags = "time schedule sunrise",
              .placeholder = "07:30",
          }
      ),
  };
  return s;
}

const andromeda::config::FeatureSettings& locationFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = andromeda::config::declareSettings<LocationConfig>(
      andromeda::config::RootPlace::AfterStore, "location", locationSettingsSchema()
  );
  return feature;
}
