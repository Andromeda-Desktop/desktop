#pragma once

#include "app/service_host.h"
#include "calendar/note_reminder_monitor.h"
#include "notes/notes_service.h"

class ConfigService;
class NotificationManager;

// The Notes folder and the reminders its timed lines ask for.
class NotesModule final : public ServiceModule {
public:
  NotesModule(ConfigService& config, NotificationManager& notifications);

  [[nodiscard]] std::string_view name() const override { return "notes"; }
  [[nodiscard]] bool reads(const ConfigChangeSet& change) const override;
  void start(const Config& config) override;
  void reload(const Config& config) override;

  [[nodiscard]] NotesService& service() noexcept { return m_service; }
  [[nodiscard]] NoteReminderMonitor& reminders() noexcept { return m_reminders; }

private:
  NotesService m_service;
  NoteReminderMonitor m_reminders;
};
