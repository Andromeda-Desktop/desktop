#pragma once

#include "config/feature_settings.h"
#include "shell/switcher/window_switcher_settings.h"

// How [shell.window_switcher] is stored: for the settings window's rows and the store's list of features. Code that
// only reads the settings includes window_switcher_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<WindowSwitcherSettings>& windowSwitcherSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& windowSwitcherFeatureSettings();
