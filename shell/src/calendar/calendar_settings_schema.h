#pragma once

#include "calendar/calendar_settings.h"
#include "config/feature_settings.h"

// How [calendar] is stored: for the store's list of features. Code that only reads the settings includes
// calendar_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<CalendarConfig>& calendarSettingsSchema();
[[nodiscard]] const andromeda::config::schema::Schema<CalendarConfig::Reminders>& calendarRemindersSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& calendarFeatureSettings();
