#include "system/automount_settings.h"

#include "config/config_types.h"
#include "config/feature_settings.h"

using namespace andromeda::config::schema;

bool automountDrives(const Config& config) { return config.shell.features.get<AutomountSettings>().drives; }

const andromeda::config::FeatureSettings& automountFeatureSettings() {
  static const Schema<AutomountSettings> schema = {
      field(
          &AutomountSettings::drives, "automount_drives",
          RowSpec{
              .section = "devices",
              .group = "removable-media",
              .label = "shell.automount-drives",
              .tags = "usb drive disk stick card mount removable",
          }
      ),
  };
  static const andromeda::config::FeatureSettings feature =
      andromeda::config::declareKeys<AutomountSettings>("shell", "automount", schema);
  return feature;
}
