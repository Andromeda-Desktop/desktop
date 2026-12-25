#pragma once

#include "notes/store.h"

#include <expected>
#include <filesystem>
#include <string>
#include <string_view>

// Pictures and files a note points to, kept in the Notes folder.
namespace desk::notes {

  // Hidden at the root of the Notes folder: never a notebook.
  inline constexpr std::string_view kFilesFolder = ".files";

  // A file to keep: the one at `source`, or `bytes` under `name` when there is no source.
  struct Attachment {
    std::filesystem::path source;
    std::string name;
    std::string bytes;
  };

  // The longest path below the Notes folder that a copy of `file` can get. Reads no disk.
  [[nodiscard]] std::filesystem::path longestPath(const Attachment& file);

  // The path of `file` below the Notes folder `root`. A file already inside stays where it is; any other is copied to
  // `.files`, where a taken name gets " 2" unless the bytes are equal. Blocks on the disk: call on a worker thread.
  [[nodiscard]] std::expected<std::filesystem::path, Failure>
  attach(const std::filesystem::path& root, const Attachment& file);

} // namespace desk::notes
