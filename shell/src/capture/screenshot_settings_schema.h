#pragma once

#include "capture/screenshot_settings.h"
#include "config/feature_settings.h"

// How [shell.screenshot] is stored: for the settings window's rows and the store's list of features. Code that only
// reads the settings includes screenshot_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<ScreenshotSettings>& screenshotSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& screenshotFeatureSettings();
