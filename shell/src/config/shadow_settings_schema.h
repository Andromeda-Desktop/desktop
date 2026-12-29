#pragma once

#include "config/feature_settings.h"
#include "config/shadow_settings.h"

// How [shell.shadow] is stored: for the settings window's rows and the store's list of features.
[[nodiscard]] const andromeda::config::schema::Schema<ShadowStyle>& shadowSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& shadowFeatureSettings();
