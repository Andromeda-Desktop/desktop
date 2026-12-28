#pragma once

#include "config/feature_settings.h"
#include "shell/panel/panel_settings.h"

// How [shell.panel] is stored: for the store's list of features. Code that only reads the settings includes
// panel_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<ShellPanelConfig>& panelSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& panelFeatureSettings();
