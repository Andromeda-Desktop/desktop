#pragma once

#include "config/feature_settings.h"
#include "notes/notes_settings.h"

// How [notes] is stored: for the store's list of features. Code that only reads the settings includes
// notes_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<NotesConfig>& notesSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& notesFeatureSettings();
