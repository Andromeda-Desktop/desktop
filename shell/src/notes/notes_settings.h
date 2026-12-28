#pragma once

struct Config;

// [notes]
struct NotesConfig {
  bool reminders = true; // a line with a day and a time notifies then

  bool operator==(const NotesConfig&) const = default;
};

// The [notes] settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const NotesConfig& notesSettings(const Config& config);
