#pragma once

#include "alerts/battery_settings.h"
#include "config/feature_settings.h"

// How [battery] is stored: for the store's list of features. Code that only reads the settings includes
// battery_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<BatteryConfig>& batterySettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& batteryFeatureSettings();
