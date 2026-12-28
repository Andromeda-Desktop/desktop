#include "system/system_settings.h"

#include "config/config_types.h"
#include "system/system_settings_schema.h"

#include <cstdint>

using namespace andromeda::config::schema;

namespace {

  const Schema<SystemConfig::BackgroundConfig>& systemBackgroundSchema() {
    static const Schema<SystemConfig::BackgroundConfig> s = {
        field(
            &SystemConfig::BackgroundConfig::warn, "warn",
            RowSpec{
                .section = "system",
                .group = "monitor",
                .label = "services.background-warning",
                .tags = "activity background services autostart memory warning notification",
            }
        ),
        field(&SystemConfig::BackgroundConfig::memoryMb, "memory_mb", Range<std::int64_t>{50, 8192}),
        field(&SystemConfig::BackgroundConfig::minUptimeMinutes, "min_uptime_minutes", Range<std::int64_t>{1, 1440}),
    };
    return s;
  }

} // namespace

const SystemConfig& systemSettings(const Config& config) { return config.features.get<SystemConfig>(); }

const Schema<SystemConfig>& systemSettingsSchema() {
  static const Schema<SystemConfig> s = {
      subTable(&SystemConfig::background, "background", systemBackgroundSchema()),
  };
  return s;
}

const andromeda::config::FeatureSettings& systemFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = andromeda::config::declareSettings<SystemConfig>(
      andromeda::config::RootPlace::AfterStore, "system", systemSettingsSchema()
  );
  return feature;
}
