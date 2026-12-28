#pragma once

#include "config/feature_settings.h"
#include "system/night_light_settings.h"

// How [nightlight] is stored: for the store's list of features. Code that only reads the settings includes
// night_light_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<NightLightConfig>& nightLightSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& nightLightFeatureSettings();
