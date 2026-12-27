#pragma once

#include "config/feature_settings.h"
#include "idle/idle_settings.h"

// How [idle] is stored: for the store's list of features. Code that only reads the settings includes idle_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<IdleSettings>& idleSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& idleFeatureSettings();
