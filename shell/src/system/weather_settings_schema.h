#pragma once

#include "config/feature_settings.h"
#include "system/weather_settings.h"

// How [weather] is stored: for the store's list of features. Code that only reads the settings includes
// weather_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<WeatherConfig>& weatherSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& weatherFeatureSettings();
