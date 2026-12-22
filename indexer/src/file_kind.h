#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace andromeda::index {

  // What an index row is; the value is stored in files.is_dir. A Repo is a folder that holds .git; search
  // lists the files below it after all others.
  enum class EntryType : std::uint8_t { File = 0, Folder = 1, Repo = 2 };

  // What a query's kind:<word> filter selects. Files are sorted by extension; Other matches no filter.
  enum class FileKind : std::uint8_t { Any, Folder, Repo, Pdf, Image, Video, Audio, Doc, Sheet, Slides, Other };

  [[nodiscard]] FileKind fileKind(std::string_view name, EntryType type);
  // An entry of kind `entry` passes the filter `filter`: Any passes all, and a Repo is a Folder too.
  [[nodiscard]] inline bool kindMatches(FileKind entry, FileKind filter) {
    return filter == FileKind::Any || entry == filter || (filter == FileKind::Folder && entry == FileKind::Repo);
  }
  // The type a files.is_dir value names; an unknown value is a folder.
  [[nodiscard]] EntryType entryTypeOf(int stored);
  // The kind for a filter word (folder repo pdf image video audio doc sheet slides), or nullopt.
  [[nodiscard]] std::optional<FileKind> parseKind(std::string_view word);

} // namespace andromeda::index
