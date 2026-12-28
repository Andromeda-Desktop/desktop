#pragma once

#include "config/feature_settings.h"
#include "control_center/control_center_settings.h"

// How [control_center] is stored: for the store's list of features. Code that only reads the settings includes
// control_center_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<ControlCenterConfig>& controlCenterSettingsSchema();
// The settings rows of [control_center.calendar].
[[nodiscard]] const andromeda::config::schema::Schema<ControlCenterConfig::CalendarTabConfig>& calendarTabRowsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& controlCenterFeatureSettings();
