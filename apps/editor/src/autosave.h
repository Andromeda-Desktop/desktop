#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>

namespace editor {

  // One tab's autosave mode. Armed is the only state with a live timer.
  enum class Autosave : std::uint8_t { Idle, Armed, Writing, Conflict, Failed };

  enum class AutosaveEvent : std::uint8_t {
    Edit,             // the buffer has unsaved edits (an edit, a closed prompt, the setting turned on)
    TimerFired,       // the one-second timer ran out
    WriteStarted,     // a write the user asked for begins
    WriteDone,        // a write reached the disk
    WriteFailed,      // a write failed for a reason other than a changed file
    ExternalChange,   // another program changed or deleted the file: seen on disk, or a write refused
    ConflictResolved, // the tab and its file agree again: a write replaced it, or the tab read it
    SettingOff,
    Close,            // the tab or the app closes
  };

  // Whether autosave wants this tab now: setting on, a saveable file of its own, no prompt open for it, unsaved edits.
  enum class Eligibility : std::uint8_t { No, Yes };

  inline constexpr auto kAutosaveDelay = std::chrono::milliseconds(1000);

  inline constexpr std::array kAutosaveStates{Autosave::Idle, Autosave::Armed, Autosave::Writing, Autosave::Conflict,
                                              Autosave::Failed};
  inline constexpr std::array kAutosaveEvents{AutosaveEvent::Edit, AutosaveEvent::TimerFired,
                                              AutosaveEvent::WriteStarted, AutosaveEvent::WriteDone,
                                              AutosaveEvent::WriteFailed, AutosaveEvent::ExternalChange,
                                              AutosaveEvent::ConflictResolved, AutosaveEvent::SettingOff,
                                              AutosaveEvent::Close};

  // The state after `event`, or nullopt when the event cannot happen in `from` (the caller keeps its state).
  [[nodiscard]] std::optional<Autosave> step(Autosave from, AutosaveEvent event, Eligibility eligible);

} // namespace editor
