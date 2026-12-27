#include "calendar/note_reminder_monitor.h"

#include "calendar/calendar_reminders.h"
#include "config/config_service.h"
#include "core/log.h"
#include "i18n/i18n.h"
#include "notes/notes_service.h"
#include "notification/notification_manager.h"
#include "app_catalog/desktop_entry.h"
#include "system/desktop_entry_launch.h"
#include "time/time_format.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <utility>

namespace {

  constexpr Logger kLog("note-reminders");

  constexpr std::string_view kStateOwner = "note_reminders";
  constexpr std::string_view kUntilKey = "reminded_until";
  constexpr std::string_view kNotesApp = "dev.andromeda.Notes";
  constexpr std::size_t kMaxTrackedSummaries = 8;

  using note_reminders::Instant;
  using note_reminders::Reminder;
  using std::chrono::system_clock;

  Instant now() { return std::chrono::floor<std::chrono::seconds>(system_clock::now()); }

  const std::chrono::time_zone* zone() {
    try {
      return std::chrono::current_zone();
    } catch (const std::runtime_error& error) {
      kLog.warn("no time zone, note reminders wait: {}", error.what());
      return nullptr;
    }
  }

  // The line's time as its notification states it: with the date when that is not today.
  std::string timeText(desk::notes::LocalTime at, const std::chrono::time_zone& in, const ShellConfig& shell) {
    const std::int64_t instant = calendar::localInstant(at, in).time_since_epoch().count();
    std::string time = formatLocalUnixTime(instant, shell.timeFormat);
    if (std::chrono::floor<std::chrono::days>(at) == std::chrono::floor<std::chrono::days>(in.to_local(now()))) {
      return time;
    }
    return i18n::tr(
        "notifications.internal.note-reminder-when", "date", formatLocalUnixTime(instant, shell.dateFormat), "time", time
    );
  }

  NotificationRequest request() {
    NotificationRequest out;
    // One name for every note notification, so a notification filter can target them.
    out.appName = i18n::tr("notifications.internal.notes");
    out.urgency = Urgency::Normal; // Urgency::Low is excluded from history unconditionally
    out.origin = NotificationOrigin::Internal;
    out.dndPolicy = NotificationDndPolicy::Respect;
    out.persistInHistory = true;
    out.icon = std::string("andromeda-glyph:notes");
    return out;
  }

  void openNotes(std::string action, std::vector<std::string> arguments, const std::string& activationToken) {
    (void)desktop_entry_launch::launchAction(
        DesktopAction{.id = std::move(action)}, kNotesApp, {}, false,
        {.activationToken = activationToken, .dbusActivatable = true, .actionArguments = std::move(arguments)}
    );
  }

} // namespace

NoteReminderMonitor::NoteReminderMonitor(
    ConfigService& configService, NotificationManager& notifications, NotesService& notes
)
    : m_configService(configService), m_notifications(notifications), m_notes(notes) {}

void NoteReminderMonitor::initialize() {
  m_notes.addChangeCallback([this](const std::vector<desk::notes::TimedLine>& appeared) { onNotesChanged(appeared); });
  m_notifications.addInternalActionCallback([this](
                                                std::uint32_t id, const std::string& actionKey,
                                                const std::string& activationToken, const std::string& /*sender*/
                                            ) { onAction(id, actionKey, activationToken); });
  apply();
}

void NoteReminderMonitor::onConfigReload() { apply(); }

void NoteReminderMonitor::apply() {
  if (!m_configService.config().notes.reminders) {
    if (m_engine != nullptr) {
      m_engine->closeAll();
      m_engine.reset();
      m_engineAlive.reset();
      m_notes.stop();
    }
    // Turned on again, it starts from that moment: what passed while it was off stays quiet.
    if (const auto until = m_configService.stateString(kStateOwner, kUntilKey); until && !until->empty()) {
      (void)m_configService.setStateString(kStateOwner, kUntilKey, "");
    }
    return;
  }
  const std::chrono::time_zone* in = zone();
  if (m_engine != nullptr || in == nullptr) {
    return;
  }
  std::optional<Instant> remembered;
  if (const auto text = m_configService.stateString(kStateOwner, kUntilKey)) {
    std::int64_t seconds = 0;
    if (const auto [end, error] = std::from_chars(text->data(), text->data() + text->size(), seconds);
        error == std::errc() && end == text->data() + text->size()) {
      remembered = Instant(std::chrono::seconds(seconds));
    }
  }
  m_engineAlive = std::make_shared<int>(0);
  m_engine = std::make_unique<note_reminders::Reminders>(hooks(), remembered);
  m_notes.start();
  m_engine->evaluate(now(), *in);
}

note_reminders::Reminders::Hooks NoteReminderMonitor::hooks() {
  return {
      .due =
          [this](note_reminders::Query query, std::function<void(note_reminders::Due)> reply) {
            m_notes.ask<note_reminders::Due>(
                [query](desk::notes::Index& index, desk::notes::Store& store) {
                  return note_reminders::due(index, store, query);
                },
                [alive = std::weak_ptr(m_engineAlive), reply = std::move(reply)](note_reminders::Due found) {
                  if (!alive.expired()) {
                    reply(std::move(found));
                  }
                }
            );
          },
      .stillOpen =
          [this](std::vector<Reminder> shown, std::function<void(std::vector<std::optional<Reminder>>)> reply) {
            m_notes.ask<std::vector<std::optional<Reminder>>>(
                [shown = std::move(shown)](desk::notes::Index& index, desk::notes::Store& store) {
                  return note_reminders::stillOpen(index, store, shown);
                },
                [alive = std::weak_ptr(m_engineAlive),
                 reply = std::move(reply)](std::vector<std::optional<Reminder>> open) {
                  if (!alive.expired()) {
                    reply(std::move(open));
                  }
                }
            );
          },
      .notify = [this](const Reminder& line) { return notify(line); },
      .summary = [this](std::vector<Reminder> more) { summary(more.size()); },
      .close = [this](std::uint32_t id) { (void)m_notifications.close(id); },
      .remember =
          [this](Instant until) {
            (void)m_configService.setStateString(
                kStateOwner, kUntilKey, std::to_string(until.time_since_epoch().count())
            );
          },
  };
}

int NoteReminderMonitor::pollTimeoutMs() const {
  return m_engine != nullptr ? calendar::reminderPollTimeoutMs(m_engine->nextWake()) : -1;
}

void NoteReminderMonitor::dispatch(const std::vector<pollfd>& /*fds*/, std::size_t /*startIdx*/) {
  // Every turn of the loop comes here: only a passed deadline or a clock set back is worth the worker's time.
  if (m_engine == nullptr || !m_engine->wants(now())) {
    return;
  }
  if (const std::chrono::time_zone* in = zone()) {
    m_engine->evaluate(now(), *in);
  }
}

void NoteReminderMonitor::onNotesChanged(const std::vector<desk::notes::TimedLine>& appeared) {
  if (const std::chrono::time_zone* in = zone(); in != nullptr && m_engine != nullptr) {
    m_engine->changed(appeared, now(), *in);
  }
}

std::uint32_t NoteReminderMonitor::notify(const Reminder& line) {
  const std::chrono::time_zone* in = zone();
  if (in == nullptr) {
    return 0;
  }
  const std::string time = timeText(line.at, *in, m_configService.config().shell);
  NotificationRequest out = request();
  out.summary = line.words.empty() ? line.title : line.words;
  out.body = line.words.empty()
      ? time
      : i18n::tr("notifications.internal.note-reminder-body", "title", line.title, "time", time);
  out.timeout = 0; // until dismissed
  out.actions = {"default", i18n::tr("notifications.internal.note-reminder-open")};
  if (line.check) {
    out.actions.insert(out.actions.end(), {"done", i18n::tr("notifications.internal.note-reminder-done")});
  }
  out.actions.insert(out.actions.end(), {"later", i18n::tr("notifications.internal.note-reminder-later")});
  return m_notifications.addOrReplace(std::move(out));
}

void NoteReminderMonitor::summary(std::size_t more) {
  NotificationRequest out = request();
  out.summary = i18n::trp("notifications.internal.note-reminder-more", static_cast<long>(more));
  out.timeout = 0;
  out.actions = {"default", i18n::tr("notifications.internal.note-reminder-open")};
  if (const std::uint32_t id = m_notifications.addOrReplace(std::move(out)); id != 0) {
    m_summaries.push_back(id);
    if (m_summaries.size() > kMaxTrackedSummaries) {
      m_summaries.erase(m_summaries.begin());
    }
  }
}

void NoteReminderMonitor::onAction(std::uint32_t id, const std::string& key, const std::string& activationToken) {
  if (key == "default" && std::erase(m_summaries, id) > 0) {
    openNotes("today", {}, activationToken);
    return;
  }
  const auto line = m_engine != nullptr ? m_engine->take(id) : std::nullopt;
  if (!line) {
    return;
  }
  if (key == "default") {
    openNotes("open-note", {line->path.string(), std::to_string(line->line.index), line->line.content}, activationToken);
  } else if (key == "done") {
    change(*line, desk::notes::CheckLine{line->line, true});
  } else if (key == "later") {
    const std::chrono::time_zone* in = zone();
    if (in == nullptr) {
      return;
    }
    const auto later = std::chrono::floor<std::chrono::minutes>(in->to_local(now() + std::chrono::hours(1)));
    const auto day = std::chrono::floor<std::chrono::days>(later);
    change(*line, desk::notes::RetimeLine{line->line, {std::chrono::year_month_day(day), later - day}});
  }
}

void NoteReminderMonitor::change(const Reminder& line, desk::notes::LineEdit edit) {
  using Outcome = std::optional<desk::notes::Failure>;
  m_notes.ask<Outcome>(
      [path = line.path, edit = std::move(edit)](desk::notes::Index&, desk::notes::Store& store) -> Outcome {
        const auto result = store.edit(path, edit);
        return result ? Outcome() : Outcome(result.error());
      },
      [this, line](Outcome failure) {
        if (!failure) {
          return;
        }
        const bool gone =
            *failure == desk::notes::Failure::LineNotFound || *failure == desk::notes::Failure::Missing;
        if (!gone) {
          kLog.warn("could not change {}: failure {}", line.path.string(), static_cast<int>(*failure));
        }
        say(line, gone ? "notifications.internal.note-reminder-gone" : "notifications.internal.note-reminder-failed");
      }
  );
}

void NoteReminderMonitor::say(const Reminder& line, std::string_view key) {
  NotificationRequest out = request();
  out.summary = line.words.empty() ? line.title : line.words;
  out.body = i18n::tr(key);
  (void)m_notifications.addOrReplace(std::move(out));
}
