#pragma once

#include "config/feature_settings.h"
#include "shell/osk/osk_settings.h"

// How [on_screen_keyboard] is stored: for the store's list of features. Code that only reads the settings includes
// osk_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<OnScreenKeyboardConfig>& onScreenKeyboardSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& onScreenKeyboardFeatureSettings();
