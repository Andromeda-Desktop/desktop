#pragma once

#include <string_view>

namespace andromeda::index {

  // Folder names never indexed: generated or vendored trees that hold no user documents.
  [[nodiscard]] bool skipFolderName(std::string_view name);

  // Hidden entries (leading dot) are never indexed.
  [[nodiscard]] inline bool hiddenName(std::string_view name) { return name.starts_with('.'); }

  // A folder holding one of these markers is skipped with everything below it (build output, opt-out markers).
  [[nodiscard]] bool skipMarkerName(std::string_view name);

  // The files below a folder with one of these in it are the parts of a program, a game or a project: its sounds and
  // pictures are no music and no photos of the user. `folded`: the name as foldName gives it.
  [[nodiscard]] bool programFile(std::string_view folded);
  // Folders of sounds for a phone or of a chat app's own stickers and voice messages, and where Steam keeps its games.
  [[nodiscard]] bool programFolder(std::string_view folded);

  // The marker that makes a folder a repository (EntryType::Repo).
  inline constexpr std::string_view kRepoMarker = ".git";

} // namespace andromeda::index
