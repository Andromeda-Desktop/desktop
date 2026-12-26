#pragma once

#include "tab_set.h"

#include <filesystem>
#include <optional>

// The last step of a save: a finished file next to the document takes its place, or a name of its own beside it.
namespace viewer {

  // The version of `target` on disk when it is not `known`; nothing when it is, or when there is no file.
  [[nodiscard]] std::optional<FileId> otherVersion(const std::filesystem::path& target, const std::optional<FileId>& known);

  struct Placed {
    std::filesystem::path path; // where the file is now; empty when it was not placed
    std::optional<FileId> file;
    std::optional<FileId> other; // the version that is there instead of the one the save may replace
    [[nodiscard]] bool ok() const { return !path.empty(); }
  };

  // Both take `part`, in the folder of `target`, and remove it when they do not place it. They wait for the disk.
  // Renames `part` over `target`, only while that is still the version `over`.
  [[nodiscard]] Placed placeOver(const std::filesystem::path& part, const std::filesystem::path& target,
                                 const std::optional<FileId>& over);
  // Names `part` "Report (edited).pdf", or "Report (edited 2).pdf" and so on; never replaces a file.
  [[nodiscard]] Placed placeBeside(const std::filesystem::path& part, const std::filesystem::path& target);

} // namespace viewer
