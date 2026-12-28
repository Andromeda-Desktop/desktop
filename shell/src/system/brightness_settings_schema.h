#pragma once

#include "config/feature_settings.h"
#include "system/brightness_settings.h"

// How [brightness] is stored: for the store's list of features. Code that only reads the settings includes
// brightness_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<BrightnessConfig>& brightnessSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& brightnessFeatureSettings();
