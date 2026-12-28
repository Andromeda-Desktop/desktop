#include "system/brightness_settings.h"

#include "config/config_types.h"
#include "config/schema/ranges.h"
#include "system/brightness_settings_schema.h"

using namespace andromeda::config::schema;

const BrightnessConfig& brightnessSettings(const Config& config) { return config.features.get<BrightnessConfig>(); }

namespace {

  const Schema<BrightnessMonitorOverride>& brightnessMonitorSchema() {
    static const Schema<BrightnessMonitorOverride> s = {
        field(&BrightnessMonitorOverride::match, "match"),
        optionalEnumField(&BrightnessMonitorOverride::backend, "backend", kBrightnessBackendPreferences),
        field(&BrightnessMonitorOverride::backlightDevice, "backlight_device"),
        field(&BrightnessMonitorOverride::ddcBus, "ddc_bus"),
        optionalFloatField(&BrightnessMonitorOverride::scheduledDay, "scheduled_day", kUnitRange),
        optionalFloatField(&BrightnessMonitorOverride::scheduledNight, "scheduled_night", kUnitRange),
    };
    return s;
  }

} // namespace

const Schema<BrightnessConfig>& brightnessSettingsSchema() {
  static const Schema<BrightnessConfig> s = {
      field(
          &BrightnessConfig::enableDdcutil, "enable_ddcutil",
          RowSpec{
              .section = "services",
              .group = "brightness",
              .label = "services.ddcutil",
              .tags = "monitor ddcutil",
              .needs = RowSpec::Needs::Ddcutil,
              .missingKey = "requires-ddcutil",
          }
      ),
      field(
          &BrightnessConfig::syncBrightnessOfAllMonitors, "sync_all_monitors",
          RowSpec{
              .section = "services",
              .group = "brightness",
              .label = "services.sync-monitor-brightness",
              .tags = "monitor brightness",
          }
      ),
      field(&BrightnessConfig::ddcutilIgnoreMmids, "ignore_mmids"),
      field(
          &BrightnessConfig::minimumBrightness, "minimum_brightness", kUnitRange,
          RowSpec{
              .kind = RowSpec::Kind::Slider,
              .section = "services",
              .group = "brightness",
              .label = "services.minimum-brightness",
              .tags = "floor clamp",
          }
      ),
      field(
          &BrightnessConfig::automatic, "automatic",
          RowSpec{
              .section = "services",
              .group = "brightness",
              .label = "services.automatic-brightness",
              .tags = "ambient light sensor auto adaptive",
              .hideWithout = RowSpec::Needs::LightSensor,
          }
      ),
      field(
          &BrightnessConfig::scheduled, "scheduled",
          RowSpec{
              .section = "services",
              .group = "brightness",
              .label = "services.scheduled-brightness",
              .tags = "schedule sunrise sunset night day dim",
          }
      ),
      field(
          &BrightnessConfig::scheduledDay, "scheduled_day", kUnitRange,
          RowSpec{
              .kind = RowSpec::Kind::Slider,
              .section = "services",
              .group = "brightness",
              .label = "services.scheduled-day-brightness",
              .tags = "schedule day sunrise",
          }
      ),
      field(
          &BrightnessConfig::scheduledNight, "scheduled_night", kUnitRange,
          RowSpec{
              .kind = RowSpec::Kind::Slider,
              .section = "services",
              .group = "brightness",
              .label = "services.scheduled-night-brightness",
              .tags = "schedule night sunset dim",
          }
      ),
      // Map key seeds `match`; an explicit `match` key inside overrides it.
      namedMap<BrightnessConfig, BrightnessMonitorOverride>(
          &BrightnessConfig::monitorOverrides, "monitor", brightnessMonitorSchema(),
          [](BrightnessMonitorOverride& o, std::string_view name) { o.match = std::string(name); },
          [](const BrightnessMonitorOverride& o) { return o.match; }
      ),
  };
  return s;
}

const andromeda::config::FeatureSettings& brightnessFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = andromeda::config::declareSettings<BrightnessConfig>(
      andromeda::config::RootPlace::AfterStore, "brightness", brightnessSettingsSchema()
  );
  return feature;
}
