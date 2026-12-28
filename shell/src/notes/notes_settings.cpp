#include "notes/notes_settings.h"

#include "config/config_types.h"
#include "notes/notes_settings_schema.h"

using namespace andromeda::config::schema;

const NotesConfig& notesSettings(const Config& config) { return config.features.get<NotesConfig>(); }

const Schema<NotesConfig>& notesSettingsSchema() {
  static const Schema<NotesConfig> s = {
      field(
          &NotesConfig::reminders, "reminders",
          RowSpec{
              .section = "calendar",
              .group = "calendar-reminders",
              .label = "services.note-reminders",
              .tags = "note reminder notification alarm time",
          }
      ),
  };
  return s;
}

const andromeda::config::FeatureSettings& notesFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = andromeda::config::declareSettings<NotesConfig>(
      andromeda::config::RootPlace::AfterStore, "notes", notesSettingsSchema()
  );
  return feature;
}
