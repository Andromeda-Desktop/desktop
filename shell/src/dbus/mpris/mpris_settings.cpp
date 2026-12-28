#include "dbus/mpris/mpris_settings.h"

#include "config/config_types.h"
#include "dbus/mpris/mpris_settings_schema.h"

using namespace andromeda::config::schema;

const MprisConfig& mprisSettings(const Config& config) { return config.shell.features.get<MprisConfig>(); }

const Schema<MprisConfig>& mprisSettingsSchema() {
  static const Schema<MprisConfig> s = {
      field(&MprisConfig::blacklist, "blacklist"),
  };
  return s;
}

const andromeda::config::FeatureSettings& mprisFeatureSettings() {
  static const andromeda::config::FeatureSettings feature =
      andromeda::config::declareSettings<MprisConfig>("shell", "mpris", "window_switcher", mprisSettingsSchema());
  return feature;
}
