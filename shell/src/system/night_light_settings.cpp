#include "system/night_light_settings.h"

#include "config/config_types.h"
#include "config/schema/diagnostics.h"
#include "system/night_light_settings_schema.h"

#include <format>

using namespace andromeda::config::schema;

const NightLightConfig& nightLightSettings(const Config& config) { return config.features.get<NightLightConfig>(); }

const Schema<NightLightConfig>& nightLightSettingsSchema() {
  static const Schema<NightLightConfig> s = {
      field(
          &NightLightConfig::enabled, "enabled",
          RowSpec{
              .section = "location",
              .group = "night-light",
              .label = "services.night-light",
              .tags = "nightlight",
              .needs = RowSpec::Needs::GammaControl,
              .missingKey = "requires-gamma-control",
          }
      ),
      field(
          &NightLightConfig::force, "force",
          RowSpec{
              .section = "location", .group = "night-light", .label = "services.force-night-light", .tags = "nightlight"
          }
      ),
      field(
          &NightLightConfig::adaptive, "adaptive",
          RowSpec{
              .section = "location",
              .group = "night-light",
              .label = "services.adaptive-white-point",
              .tags = "nightlight true tone ambient white balance",
              .needs = RowSpec::Needs::GammaControl,
              .missingKey = "requires-gamma-control",
              .hideWithout = RowSpec::Needs::LightSensor,
          }
      ),
      field(
          &NightLightConfig::dayTemperature, "temperature_day",
          Range<std::int64_t>{NightLightConfig::kTemperatureMin, NightLightConfig::kTemperatureMax},
          RowSpec{
              .kind = RowSpec::Kind::Slider,
              .section = "location",
              .group = "night-light",
              .label = "services.day-temperature",
              .tags = "nightlight kelvin",
              .integer = true,
              .range =
                  {static_cast<double>(NightLightConfig::kTemperatureMin),
                   static_cast<double>(NightLightConfig::kTemperatureMax),
                   static_cast<double>(NightLightConfig::kTemperatureGap)},
          }
      ),
      field(
          &NightLightConfig::nightTemperature, "temperature_night",
          Range<std::int64_t>{NightLightConfig::kTemperatureMin, NightLightConfig::kTemperatureMax},
          RowSpec{
              .kind = RowSpec::Kind::Slider,
              .section = "location",
              .group = "night-light",
              .label = "services.night-temperature",
              .tags = "nightlight kelvin",
              .integer = true,
              .range =
                  {static_cast<double>(NightLightConfig::kTemperatureMin),
                   static_cast<double>(NightLightConfig::kTemperatureMax),
                   static_cast<double>(NightLightConfig::kTemperatureGap)},
          }
      ),
      // Day must lead night by at least the gap; pull night down, bumping day up
      // only if night would fall below the floor.
      finalize<NightLightConfig>([](NightLightConfig& nl, std::string_view path, Diagnostics& diag) {
        if (nl.dayTemperature - nl.nightTemperature >= NightLightConfig::kTemperatureGap) {
          return;
        }
        const std::int32_t origDay = nl.dayTemperature;
        const std::int32_t origNight = nl.nightTemperature;
        nl.nightTemperature = origDay - NightLightConfig::kTemperatureGap;
        if (nl.nightTemperature < NightLightConfig::kTemperatureMin) {
          nl.nightTemperature = NightLightConfig::kTemperatureMin;
          nl.dayTemperature = NightLightConfig::kTemperatureMin + NightLightConfig::kTemperatureGap;
        }
        diag.warn(
            std::string(path),
            std::format(
                "temperatures must satisfy day > night (day={}K night={}K); adjusted to day={}K night={}K", origDay,
                origNight, nl.dayTemperature, nl.nightTemperature
            )
        );
      }),
  };
  return s;
}

const andromeda::config::FeatureSettings& nightLightFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = andromeda::config::declareSettings<NightLightConfig>(
      andromeda::config::RootPlace::AfterStore, "nightlight", nightLightSettingsSchema()
  );
  return feature;
}
