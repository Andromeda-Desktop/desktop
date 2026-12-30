#pragma once

#include "config/feature_settings.h"
#include "shelf/shelf_settings.h"

// How [shell.shelf] is stored: for the settings window's rows and the store's list of features. Code that only reads
// the settings includes shelf_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<ShelfSettings>& shelfSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& shelfFeatureSettings();
