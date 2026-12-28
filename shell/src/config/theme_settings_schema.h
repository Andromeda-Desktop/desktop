#pragma once

#include "config/feature_settings.h"
#include "config/theme_settings.h"

// How [theme] is stored: for the store's list of features. Code that only reads the settings includes
// theme_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<ThemeConfig>& themeSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& themeFeatureSettings();
