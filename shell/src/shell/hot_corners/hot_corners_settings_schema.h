#pragma once

#include "config/feature_settings.h"
#include "shell/hot_corners/hot_corners_settings.h"

// How [hot_corners] is stored: for the store's list of features. Code that only reads the settings includes
// hot_corners_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<HotCornersConfig>& hotCornersSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& hotCornersFeatureSettings();
