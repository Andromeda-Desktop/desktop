#pragma once

#include "config/feature_settings.h"
#include "hooks/hook_settings.h"

// How [hooks] is stored: for the store's list of features. Code that only reads the settings includes
// hook_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<HooksConfig>& hooksSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& hooksFeatureSettings();
