#include "shell/osd/osd_settings.h"

#include "config/config_types.h"
#include "shell/osd/osd_settings_schema.h"

using namespace andromeda::config::schema;

const OsdConfig& osdSettings(const Config& config) { return config.features.get<OsdConfig>(); }

const Schema<OsdConfig>& osdSettingsSchema() {
  static const Schema<OsdConfig> s = {
      field(
          &OsdConfig::enabled, "enabled",
          RowSpec{
              .section = "notifications",
              .group = "osd",
              .label = "shell.osd-enabled",
              .tags = "hud overlay master enable disable all",
          }
      ),
  };
  return s;
}

const andromeda::config::FeatureSettings& osdFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = andromeda::config::declareSettings<OsdConfig>(
      andromeda::config::RootPlace::AfterStore, "osd", osdSettingsSchema()
  );
  return feature;
}
