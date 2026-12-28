#pragma once

#include "config/feature_settings.h"
#include "shell/osd/osd_settings.h"

// How [osd] is stored: for the store's list of features. Code that only reads the settings includes osd_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<OsdConfig>& osdSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& osdFeatureSettings();
