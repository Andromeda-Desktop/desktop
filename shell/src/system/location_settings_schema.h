#pragma once

#include "config/feature_settings.h"
#include "system/location_settings.h"

// How [location] is stored: for the store's list of features. Code that only reads the settings includes
// location_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<LocationConfig>& locationSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& locationFeatureSettings();
