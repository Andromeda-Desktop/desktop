#pragma once

#include "config/feature_settings.h"
#include "dbus/mpris/mpris_settings.h"

// How [shell.mpris] is stored: for the store's list of features. Code that only reads the settings includes
// mpris_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<MprisConfig>& mprisSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& mprisFeatureSettings();
