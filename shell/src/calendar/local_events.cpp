#include "calendar/local_events.h"

#include "core/log.h"
#include "protocols/async_file_writer.h"
#include "util/string_utils.h"

#include <algorithm>
#include <fstream>
#include <sstream>
#include <system_error>
#include <utility>

namespace calendar {

  namespace {
    constexpr Logger kLog("local-events");
    constexpr unsigned kPrivateFile = 0600;

    struct FileRead {
      bool failed = false;
      std::optional<std::string> text; // nullopt: no such file
    };

    FileRead readFile(const std::filesystem::path& path) {
      std::error_code ec;
      if (!std::filesystem::exists(path, ec)) {
        return {.failed = static_cast<bool>(ec)};
      }
      std::ifstream file(path, std::ios::binary);
      std::ostringstream text;
      if (!file || (file.peek() != std::ifstream::traits_type::eof() && !(text << file.rdbuf()))) {
        return {.failed = true};
      }
      return {.text = text.str()};
    }

    bool writeFile(const std::filesystem::path& path, const std::optional<std::string>& text) {
      std::error_code ec;
      if (!text.has_value()) {
        // A removal can follow the write that took the events over: that file's name is on the disk first.
        if (!andromeda::syncPublishedPath(path.parent_path())) {
          return false;
        }
        std::filesystem::remove(path, ec);
        return !ec;
      }
      const auto mode = std::filesystem::exists(path, ec) ? std::nullopt : std::optional(kPrivateFile);
      return andromeda::writeFileReplacing(path, *text, {.fileMode = mode, .synced = true});
    }
  } // namespace

  EditStatus applyChanges(const std::vector<FileChange>& changes) {
    for (const FileChange& change : changes) {
      const FileRead now = readFile(change.path);
      if (now.failed) {
        return EditStatus::FileError;
      }
      if (now.text != change.before) {
        return EditStatus::FileChanged;
      }
    }
    for (auto it = changes.begin(); it != changes.end(); ++it) {
      if (writeFile(it->path, it->after)) {
        continue;
      }
      kLog.warn("could not write {}", it->path.string());
      while (it != changes.begin()) {
        --it;
        if (!writeFile(it->path, it->before)) {
          kLog.error("could not restore {}", it->path.string());
        }
      }
      return EditStatus::FileError;
    }
    return EditStatus::Done;
  }

  std::vector<FileChange> reversed(std::vector<FileChange> changes) {
    std::ranges::reverse(changes);
    for (FileChange& change : changes) {
      std::swap(change.before, change.after);
    }
    return changes;
  }

  EventEditResult runEventEdit(const EventEdit& edit, TimePoint now) {
    EventEditResult result{.id = edit.kind == EventEdit::Kind::Add ? StringUtils::generateUuid() : edit.id};
    TextEdit text;
    if (edit.kind == EventEdit::Kind::Add) {
      text = newEventText(edit.draft, result.id, now);
      result.changes.push_back({.path = edit.path / (result.id + ".ics"), .after = std::move(text.text)});
    } else {
      const FileRead file = readFile(edit.path);
      if (!file.text.has_value()) {
        result.status = file.failed ? EditStatus::FileError : EditStatus::NotFound;
        return result;
      }
      text = edit.kind == EventEdit::Kind::Remove
          ? removeEvent(*file.text, edit.id, edit.occurrence, edit.scope, now)
          : changeEvent(*file.text, edit.id, edit.occurrence, edit.scope, edit.draft, StringUtils::generateUuid(), now);
      if (text.text != file.text) {
        result.changes.push_back({.path = edit.path, .before = file.text, .after = std::move(text.text)});
      }
      if (!text.laterText.empty()) {
        result.id = text.laterId;
        // First, so that a failure in between shows the later events twice and does not lose them.
        result.changes.insert(
            result.changes.begin(),
            {.path = edit.path.parent_path() / (text.laterId + ".ics"), .after = std::move(text.laterText)}
        );
      }
    }
    result.status = text.status == EditStatus::Done ? applyChanges(result.changes) : text.status;
    if (result.status != EditStatus::Done) {
      result.changes.clear();
    }
    return result;
  }

  std::optional<EventDraft>
  readEventFile(const std::filesystem::path& path, const std::string& id, std::optional<TimePoint> occurrence) {
    const FileRead file = readFile(path);
    return file.text.has_value() ? readEvent(*file.text, id, occurrence) : std::nullopt;
  }

  bool makeCalendarFolder(const std::filesystem::path& folder, const std::string& name, const std::string& colorHex) {
    std::error_code ec;
    if (std::filesystem::exists(folder / "displayname", ec)) {
      return true;
    }
    const andromeda::ReplaceOptions created{.fileMode = kPrivateFile, .synced = true};
    return andromeda::writeFileReplacing(folder / "color", colorHex + "\n", created)
        && andromeda::writeFileReplacing(folder / "displayname", name + "\n", created);
  }

} // namespace calendar
