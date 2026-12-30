#pragma once

#include "config/feature_settings.h"
#include "lockscreen/lockscreen_settings.h"

// How [lockscreen] is stored: for the store's list of features. Code that only reads the settings includes
// lockscreen_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<LockscreenConfig>& lockscreenSettingsSchema();
// [lockscreen.screensaver]
[[nodiscard]] const andromeda::config::schema::Schema<LockSaverConfig>& lockSaverRowsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& lockscreenFeatureSettings();
