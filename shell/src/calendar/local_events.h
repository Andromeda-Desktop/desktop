#pragma once

#include "calendar/event_edit.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

// Adding, changing and removing events in folders of .ics files, with what undo needs. Blocks on the disk: callers
// run it on a worker.
namespace calendar {

  struct FileChange {
    std::filesystem::path path;
    std::optional<std::string> before; // nullopt: the file did not exist
    std::optional<std::string> after;  // nullopt: the file is removed
  };

  struct EventEdit {
    enum class Kind : std::uint8_t { Add, Change, Remove };
    Kind kind = Kind::Add;
    std::filesystem::path path; // Add: the calendar's folder. Otherwise CalendarEvent::path.
    std::string id;             // CalendarEvent::id; Add makes one
    std::optional<TimePoint> occurrence;
    EditScope scope = EditScope::All;
    EventDraft draft;
  };

  struct EventEditResult {
    EditStatus status = EditStatus::Done;
    std::string id; // of the added or changed event; of the later events after a split
    std::vector<FileChange> changes;
  };

  // Writes every change or none. A file that is not as `before` says was changed by someone else since: FileChanged.
  [[nodiscard]] EditStatus applyChanges(const std::vector<FileChange>& changes);

  // The changes that take these back.
  [[nodiscard]] std::vector<FileChange> reversed(std::vector<FileChange> changes);

  [[nodiscard]] EventEditResult runEventEdit(const EventEdit& edit, TimePoint now);

  // The event as a form shows it, from its file.
  [[nodiscard]] std::optional<EventDraft>
  readEventFile(const std::filesystem::path& path, const std::string& id, std::optional<TimePoint> occurrence);

  // Makes `folder` a calendar with this name and color, unless it is one already. False when the disk refuses.
  [[nodiscard]] bool
  makeCalendarFolder(const std::filesystem::path& folder, const std::string& name, const std::string& colorHex);

} // namespace calendar
