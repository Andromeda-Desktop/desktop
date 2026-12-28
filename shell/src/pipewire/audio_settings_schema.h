#pragma once

#include "config/feature_settings.h"
#include "pipewire/audio_settings.h"

// How [audio] is stored: for the store's list of features. Code that only reads the settings includes audio_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<AudioConfig>& audioSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& audioFeatureSettings();
