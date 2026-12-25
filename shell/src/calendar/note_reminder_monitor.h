#pragma once

#include "calendar/note_reminders.h"
#include "core/poll_source.h"
#include "notes/index.h"
#include "notes/store.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

class ConfigService;
class NotesService;
class NotificationManager;

// Note reminders in the shell: the engine of calendar/note_reminders.h with the notes worker, the notifications and
// their actions. A poll source for its one deadline, as CalendarReminderMonitor has.
class NoteReminderMonitor final : public PollSource {
public:
  NoteReminderMonitor(ConfigService& configService, NotificationManager& notifications, NotesService& notes);

  void initialize();
  void onConfigReload();

  [[nodiscard]] int pollTimeoutMs() const override;
  void dispatch(const std::vector<pollfd>& fds, std::size_t startIdx) override;

private:
  void doAddPollFds(std::vector<pollfd>& /*fds*/) override {}

  // Follows the setting: reads the notes only while reminders are on.
  void apply();
  void onNotesChanged(const std::vector<desk::notes::TimedLine>& appeared);
  void onAction(std::uint32_t id, const std::string& key, const std::string& activationToken);
  [[nodiscard]] note_reminders::Reminders::Hooks hooks();
  [[nodiscard]] std::uint32_t notify(const note_reminders::Reminder& line);
  void summary(std::size_t more);
  void change(const note_reminders::Reminder& line, desk::notes::LineEdit edit);
  void say(const note_reminders::Reminder& line, std::string_view key);

  ConfigService& m_configService;
  NotificationManager& m_notifications;
  NotesService& m_notes;
  std::unique_ptr<note_reminders::Reminders> m_engine;
  // Ends with the engine, so that a late answer of the worker is dropped.
  std::shared_ptr<int> m_engineAlive;
  std::vector<std::uint32_t> m_summaries;
};
