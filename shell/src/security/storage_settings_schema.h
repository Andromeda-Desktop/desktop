#pragma once

#include "config/feature_settings.h"
#include "security/storage_settings.h"

// How [storage] is stored: for the store's list of features. Code that only reads the settings includes
// storage_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<StorageConfig>& storageSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& storageFeatureSettings();
