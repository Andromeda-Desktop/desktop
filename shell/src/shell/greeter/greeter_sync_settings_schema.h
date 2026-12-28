#pragma once

#include "config/feature_settings.h"
#include "shell/greeter/greeter_sync_settings.h"

// How [shell.greeter_sync] is stored: for the store's list of features. Code that only reads the settings includes
// greeter_sync_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<ShellGreeterSyncConfig>& greeterSyncSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& greeterSyncFeatureSettings();
