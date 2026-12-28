#pragma once

#include "config/feature_settings.h"
#include "system/system_settings.h"

// How [system] is stored: for the store's list of features. Code that only reads the settings includes
// system_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<SystemConfig>& systemSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& systemFeatureSettings();
