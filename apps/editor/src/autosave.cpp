#include "autosave.h"

#include <initializer_list>
#include <utility>

namespace editor {
  namespace {
    using A = Autosave;
    using E = AutosaveEvent;

    // The state an event leads to when autosave wants the tab (yes) and when it does not (no); nullopt: cannot happen.
    struct Cell {
      std::optional<Autosave> yes, no;
    };
    using Row = std::array<Cell, kAutosaveEvents.size()>;

    constexpr Cell always(Autosave to) { return {to, to}; }
    constexpr Cell by(Autosave yes, Autosave no) { return {yes, no}; }

    constexpr Row row(std::initializer_list<std::pair<AutosaveEvent, Cell>> cells) {
      Row result{};
      for (const auto& [event, cell] : cells) result[static_cast<std::size_t>(event)] = cell;
      return result;
    }

    // Idle: no timer. An edit arms it when autosave wants the tab.
    constexpr Row kIdle = row({
      {E::Edit, by(A::Armed, A::Idle)},
      {E::WriteStarted, always(A::Writing)},
      {E::ExternalChange, always(A::Conflict)},
      {E::SettingOff, always(A::Idle)},
      {E::Close, always(A::Idle)},
    });
    // Armed: the timer runs; each edit restarts it. Firing starts the write only when autosave still wants the tab.
    constexpr Row kArmed = row({
      {E::Edit, by(A::Armed, A::Idle)},
      {E::TimerFired, by(A::Writing, A::Idle)},
      {E::WriteStarted, always(A::Writing)},
      {E::ExternalChange, always(A::Conflict)},
      {E::SettingOff, always(A::Idle)},
      {E::Close, always(A::Idle)},
    });
    // Writing: one write in flight. A second one never starts (WriteStarted is refused); an edit made meanwhile is
    // still unsaved when the write ends, and that decides Armed or Idle.
    constexpr Row kWriting = row({
      {E::Edit, always(A::Writing)},
      {E::WriteDone, by(A::Armed, A::Idle)},
      {E::WriteFailed, always(A::Failed)},
      {E::ExternalChange, always(A::Conflict)},
      {E::SettingOff, always(A::Writing)},
      {E::Close, always(A::Idle)},
    });
    // Conflict: the file changed on disk. The user's choice (a write that replaces it) leaves it, and so does the file
    // holding again what the tab holds.
    constexpr Row kConflict = row({
      {E::Edit, always(A::Conflict)},
      {E::WriteStarted, always(A::Conflict)},
      {E::WriteFailed, always(A::Conflict)},
      {E::ExternalChange, always(A::Conflict)},
      {E::ConflictResolved, by(A::Armed, A::Idle)},
      {E::SettingOff, always(A::Conflict)},
      {E::Close, always(A::Idle)},
    });
    // Failed: the draft is kept and the failure shown; the next edit or a user save moves on.
    constexpr Row kFailed = row({
      {E::Edit, by(A::Armed, A::Idle)},
      {E::WriteStarted, always(A::Writing)},
      {E::ExternalChange, always(A::Conflict)},
      {E::SettingOff, always(A::Idle)},
      {E::Close, always(A::Idle)},
    });

    const Row& rowOf(Autosave from) {
      switch (from) {
        case A::Idle: return kIdle;
        case A::Armed: return kArmed;
        case A::Writing: return kWriting;
        case A::Conflict: return kConflict;
        case A::Failed: return kFailed;
      }
      __builtin_unreachable();
    }
  }

  std::optional<Autosave> step(Autosave from, AutosaveEvent event, Eligibility eligible) {
    const Cell& cell = rowOf(from)[static_cast<std::size_t>(event)];
    return eligible == Eligibility::Yes ? cell.yes : cell.no;
  }

} // namespace editor
