#pragma once

#include "config/accessibility_settings.h"
#include "config/feature_settings.h"

// How [accessibility] is stored: for the store's list of features. Code that only reads the settings includes
// accessibility_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<AccessibilityConfig>& accessibilitySettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& accessibilityFeatureSettings();
