#pragma once

#include "capture/picture_text_settings.h"
#include "config/feature_settings.h"

// How [shell.picture_text] is stored: for the store's list of features. Code that only reads the settings includes
// picture_text_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<PictureTextConfig>& pictureTextSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& pictureTextFeatureSettings();
