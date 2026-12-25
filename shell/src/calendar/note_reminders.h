#pragma once

#include "notes/index.h"
#include "notes/store.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// Which note lines remind and when. No timers, notifications or threads of its own: NoteReminderMonitor gives it
// those. A line reminds when it has a day and a time and is not ticked.
namespace note_reminders {

  using Instant = std::chrono::sys_seconds;

  // Shown notifications a change can still take away.
  inline constexpr std::size_t kMaxShown = 32;

  // A line to remind of, as its note has it.
  struct Reminder {
    std::filesystem::path path; // inside the Notes folder
    desk::notes::LineRef line;
    std::string words;
    std::string title; // of the note
    desk::notes::LocalTime at;
    bool check = false; // a check line, which can be ticked
    std::size_t lines = 0; // of the note: with the same count, another content at the same place is the line reworded
  };

  struct Query {
    Instant after; // lines later than this
    Instant until; // and not later than this
    const std::chrono::time_zone* zone = nullptr;
  };

  struct Due {
    std::vector<Reminder> lines; // soonest first
    std::optional<Instant> next; // of the first line after `until`
  };

  // These two read notes, so they run on the notes' worker.
  [[nodiscard]] Due due(const desk::notes::Index& index, const desk::notes::Store& store, const Query& query);
  // Each of `shown` as it stands now; nullopt when it is ticked, gone, deleted or at another time.
  [[nodiscard]] std::vector<std::optional<Reminder>>
  stillOpen(const desk::notes::Index& index, const desk::notes::Store& store, const std::vector<Reminder>& shown);

  // Level-triggered: evaluate() is safe at any time. Lines are reminded up to one persisted instant, written after
  // their notifications, so a crash between the two repeats a reminder and never loses one.
  class Reminders {
  public:
    struct Hooks {
      // Runs due() on the notes' worker and answers on the caller's loop, after the changes the worker saw first.
      std::function<void(Query, std::function<void(Due)>)> due;
      std::function<void(std::vector<Reminder>, std::function<void(std::vector<std::optional<Reminder>>)>)> stillOpen;
      std::function<std::uint32_t(const Reminder&)> notify; // 0 when nothing was shown
      std::function<void(std::vector<Reminder> more)> summary; // those past the few shown
      std::function<void(std::uint32_t)> close;
      std::function<void(Instant)> remember; // persists how far lines have reminded
    };

    Reminders(Hooks hooks, std::optional<Instant> remembered);

    void evaluate(Instant now, const std::chrono::time_zone& zone);
    // After the notes changed, with the timed lines that appeared.
    void changed(const std::vector<desk::notes::TimedLine>& appeared, Instant now, const std::chrono::time_zone& zone);
    [[nodiscard]] std::optional<Instant> nextWake() const { return m_next; }
    // Whether evaluate() has something to do at `now`: the next line's time has come, or the clock went back.
    [[nodiscard]] bool wants(Instant now) const { return (m_next && now >= *m_next) || now < m_now; }
    // The line a shown notification stands for, which is forgotten; nullopt for any other id.
    [[nodiscard]] std::optional<Reminder> take(std::uint32_t id);
    // Takes every shown notification away.
    void closeAll();

  private:
    void answer(const Query& query, Due found);
    void remember(Instant until);

    Hooks m_hooks;
    std::optional<Instant> m_until;      // lines up to here are done with
    std::optional<Instant> m_remembered; // what is persisted
    std::vector<desk::notes::TimedLine> m_past;
    std::deque<std::pair<std::uint32_t, Reminder>> m_shown;
    std::optional<Instant> m_next;
    Instant m_now;
    const std::chrono::time_zone* m_zone = nullptr;
    bool m_asking = false;
    bool m_again = false; // evaluate once more when the answer is in
  };

} // namespace note_reminders
