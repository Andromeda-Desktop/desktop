#pragma once

#include "config/feature_settings.h"
#include "launcher/launcher_settings.h"

// How [shell.launcher] is stored: for the settings window's rows and the store's list of features. Code that only reads
// the settings includes launcher_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<LauncherSettings>& launcherSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& launcherFeatureSettings();
