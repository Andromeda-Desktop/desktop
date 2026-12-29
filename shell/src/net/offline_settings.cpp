#include "net/offline_settings.h"

#include "config/config_types.h"
#include "config/feature_settings.h"

using namespace andromeda::config::schema;

bool offlineMode(const Config& config) { return config.shell.features.get<OfflineSettings>().offline; }

const andromeda::config::FeatureSettings& offlineFeatureSettings() {
  static const Schema<OfflineSettings> schema = {
      field(
          &OfflineSettings::offline, "offline_mode",
          RowSpec{
              .section = "security",
              .group = "network",
              .label = "shell.offline-mode",
              .tags = "network http fetch download",
          }
      ),
  };
  static const andromeda::config::FeatureSettings feature =
      andromeda::config::declareKeys<OfflineSettings>("shell", "offline", schema);
  return feature;
}
