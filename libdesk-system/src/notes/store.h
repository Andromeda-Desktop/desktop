#pragma once

#include "notes/note.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

// The one reader and writer of the Notes folder: `<folder>/[<notebook>/]<title>.md`, deleted notes under
// `<folder>/.deleted`. Every function blocks on the disk, so call it on a worker thread; the constructor touches
// nothing. A note is named by its path inside the folder; no symlink below the folder is followed.
namespace desk::notes {

  inline constexpr std::string_view kDeletedFolder = ".deleted";

  enum class Failure : std::uint8_t {
    Missing,
    // The edit would damage the note: not valid UTF-8, too large, or a line break inside one line.
    Refused,
    // The path does not name a note inside the folder, or goes through a symlink.
    Outside,
    // The line a card checks is gone.
    LineNotFound,
    // Another program kept rewriting the file.
    Busy,
    Io,
  };

  // The points of a write where a test stops it or lets another writer in.
  enum class Step : std::uint8_t { PartCreated, PartWritten, Staged, Published, Moving };

  struct Document {
    std::filesystem::path path;
    std::string text;
  };

  // A line as a card last saw it: found again by content, then by the nearest position.
  struct LineRef {
    std::string content;
    std::size_t index = 0;
  };

  struct CheckLine {
    LineRef line;
    bool done = false;
  };

  struct ChangeLine {
    LineRef line;
    std::string content;
  };

  struct AddLine {
    std::optional<LineRef> after; // none: at the end
    std::string content;
  };

  // Gives the line another day and time; LineNotFound when the line is gone.
  struct RetimeLine {
    LineRef line;
    When when;
  };

  // Each line at the end of the note; a check line joins the check list the note ends with.
  struct AppendLines {
    std::vector<std::string> lines;
  };

  using LineEdit = std::variant<CheckLine, ChangeLine, AddLine, RetimeLine, AppendLines>;

  // The edits of Store::edit, on a whole note's text that is held in memory.
  [[nodiscard]] std::expected<std::string, Failure> editText(std::string text, std::span<const LineEdit> edits);

  // Whether `note`, a path from outside, can name a note inside the folder that is not deleted.
  [[nodiscard]] bool isNotePath(const std::filesystem::path& note);

  // The file name, without `.md`, for a title.
  [[nodiscard]] std::string safeFileName(std::string_view title);

  // `<Documents>/Notes`.
  [[nodiscard]] std::filesystem::path defaultNotesFolder();

  class Store {
  public:
    // Whether `note` carries the id of another, older note: a copy gets an id of its own on its first change.
    using CopyCheck = std::function<bool(const std::filesystem::path& note, std::string_view id)>;
    using StepHook = std::function<void(Step step, const std::filesystem::path& note)>;

    Store(std::filesystem::path folder, CopyCheck isCopy, StepHook hook = {});

    [[nodiscard]] std::expected<Document, Failure> create(std::string_view notebook, std::string_view text);
    [[nodiscard]] std::expected<Document, Failure> load(const std::filesystem::path& note) const;
    // Writes `next`, the edit of `base`; what changed on disk meanwhile is merged in. A note deleted meanwhile is
    // written back. Returns the file's text, the caller's new base.
    [[nodiscard]] std::expected<Document, Failure>
    save(const std::filesystem::path& note, std::string_view base, std::string_view next);
    [[nodiscard]] std::expected<Document, Failure> edit(const std::filesystem::path& note, const LineEdit& edit);

    // Renames the file after its title; the caller does this when the user leaves the note.
    [[nodiscard]] std::expected<std::filesystem::path, Failure> followTitle(const std::filesystem::path& note);
    [[nodiscard]] std::expected<std::filesystem::path, Failure>
    move(const std::filesystem::path& note, std::string_view notebook);
    [[nodiscard]] std::expected<std::filesystem::path, Failure> remove(const std::filesystem::path& note);
    [[nodiscard]] std::expected<std::filesystem::path, Failure> restore(const std::filesystem::path& note);
    [[nodiscard]] std::expected<void, Failure> deleteForever(const std::filesystem::path& note);
    // Deletes for good a note that still holds exactly `made` and has no text below its front matter. False: it stays.
    [[nodiscard]] std::expected<bool, Failure> discardEmpty(const std::filesystem::path& note, std::string_view made);

    // Finishes writes a crash interrupted, in every folder. Each write does the same for its own folder.
    [[nodiscard]] std::expected<void, Failure> recover();

  private:
    std::filesystem::path m_folder;
    CopyCheck m_isCopy;
    StepHook m_hook;
  };

} // namespace desk::notes
