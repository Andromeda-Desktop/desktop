#pragma once

#include "config/feature_settings.h"
#include "session/session_settings.h"

// How [shell.session] is stored: for the store's list of features. Code that only reads the settings includes
// session_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<SessionSettings>& sessionSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& sessionFeatureSettings();
