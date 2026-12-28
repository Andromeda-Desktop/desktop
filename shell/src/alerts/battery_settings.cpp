#include "alerts/battery_settings.h"

#include "alerts/battery_settings_schema.h"
#include "config/config_types.h"
#include "config/schema/ranges.h"

#include <string>
#include <string_view>

using namespace andromeda::config::schema;

namespace {

  const Schema<BatteryDeviceWarningThreshold>& batteryDeviceSchema() {
    static const Schema<BatteryDeviceWarningThreshold> s = {
        field(&BatteryDeviceWarningThreshold::warningThreshold, "warning_threshold", kBatteryWarningThresholdRange),
    };
    return s;
  }

} // namespace

const BatteryConfig& batterySettings(const Config& config) { return config.features.get<BatteryConfig>(); }

const Schema<BatteryConfig>& batterySettingsSchema() {
  // Values are power-profiles-daemon profile names; empty keeps the current profile.
  const auto batteryProfileRow = [](std::string_view label, std::string_view tags) {
    return RowSpec{
        .kind = RowSpec::Kind::Select,
        .section = "system",
        .group = "battery",
        .label = label,
        .tags = tags,
        .choices = {{"", "settings.schema.system.battery-profile.keep"},
                    {"power-saver", "power.profiles.power-saver"},
                    {"balanced", "power.profiles.balanced"},
                    {"performance", "power.profiles.performance"}},
        .clearOnEmpty = true,
    };
  };
  static const Schema<BatteryConfig> s = {
      field(
          &BatteryConfig::warningThreshold, "warning_threshold", kBatteryWarningThresholdRange,
          RowSpec{
              .kind = RowSpec::Kind::Slider,
              .section = "system",
              .group = "battery",
              .label = "system.battery-warning-threshold",
              .tags = "battery low warning threshold notification",
          }
      ),
      field(
          &BatteryConfig::profileOnAc, "profile_on_ac",
          batteryProfileRow("system.battery-profile-on-ac", "power mode profile charger plugged ac")
      ),
      field(
          &BatteryConfig::profileOnBattery, "profile_on_battery",
          batteryProfileRow("system.battery-profile-on-battery", "power mode profile battery unplugged")
      ),
      // selector comes only from the map key; empty selectors are dropped.
      namedMap<BatteryConfig, BatteryDeviceWarningThreshold>(
          &BatteryConfig::deviceThresholds, "device", batteryDeviceSchema(),
          [](BatteryDeviceWarningThreshold& d, std::string_view name) { d.selector = std::string(name); },
          [](const BatteryDeviceWarningThreshold& d) { return d.selector; }, /*readSkipEmptyName=*/true
      ),
  };
  return s;
}

const andromeda::config::FeatureSettings& batteryFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = andromeda::config::declareSettings<BatteryConfig>(
      andromeda::config::RootPlace::AfterStore, "battery", batterySettingsSchema()
  );
  return feature;
}
