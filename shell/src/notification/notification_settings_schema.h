#pragma once

#include "config/feature_settings.h"
#include "notification/notification_settings.h"

// How [notification] is stored: for the store's list of features. Code that only reads the settings includes
// notification_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<NotificationSettings>& notificationSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& notificationFeatureSettings();
