#pragma once

#include "config/feature_settings.h"
#include "wallpaper/wallpaper_settings.h"

// How [wallpaper] is stored: for the store's list of features and for the Settings rows. Code that only reads the
// settings includes wallpaper_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<WallpaperAutomationConfig>& wallpaperAutomationRowsSchema();
[[nodiscard]] const andromeda::config::schema::Schema<WallpaperLiveConfig>& wallpaperLiveRowsSchema();
[[nodiscard]] const andromeda::config::schema::Schema<WallpaperConfig>& wallpaperSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& wallpaperFeatureSettings();
