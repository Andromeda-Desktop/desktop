#include "config/setup_settings.h"

#include "config/config_types.h"
#include "config/feature_settings.h"

using namespace andromeda::config::schema;

const SetupSettings& setupSettings(const Config& config) { return config.shell.features.get<SetupSettings>(); }

const andromeda::config::FeatureSettings& setupFeatureSettings() {
  static const Schema<SetupSettings> schema = {
      field(&SetupSettings::wizardEnabled, "setup_wizard_enabled"),
  };
  static const andromeda::config::FeatureSettings feature =
      andromeda::config::declareKeys<SetupSettings>("shell", "setup", schema);
  return feature;
}
