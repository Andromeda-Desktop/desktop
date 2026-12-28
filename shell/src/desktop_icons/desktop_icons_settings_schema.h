#pragma once

#include "config/feature_settings.h"
#include "desktop_icons/desktop_icons_settings.h"

// How [desktop_icons] is stored: for the store's list of features. Code that only reads the settings includes
// desktop_icons_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<DesktopIconsConfig>& desktopIconsSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& desktopIconsFeatureSettings();
