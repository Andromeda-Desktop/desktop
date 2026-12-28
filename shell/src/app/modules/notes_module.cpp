#include "app/modules/notes_module.h"

#include "config/config_types.h"
#include "notes/notes_settings.h"

NotesModule::NotesModule(ConfigService& config, NotificationManager& notifications)
    : m_service(desk::notes::defaultNotesFolder()), m_reminders(config, notifications, m_service) {}

bool NotesModule::reads(const ConfigChangeSet& change) const { return change.changed<NotesConfig>(); }

void NotesModule::start(const Config& /*config*/) { m_reminders.initialize(); }

void NotesModule::reload(const Config& /*config*/) { m_reminders.onConfigReload(); }
