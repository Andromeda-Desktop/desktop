#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// A path typed into the search field, and what stands there.
namespace launcher {

  struct TypedPath {
    std::filesystem::path folder; // absolute, the part up to the last slash
    std::string last;             // what is typed after it
  };

  // "~", "~/Doc" or "/etc/ho". A path from the root needs its second slash and a first folder that exists: "/clip" and
  // "/calc 1/2" are commands of the launcher.
  [[nodiscard]] std::optional<TypedPath> typedPath(std::string_view text);

  struct FolderEntry {
    std::filesystem::path path;
    bool folder = false;
    bool repo = false;
  };

  // At most `limit` things in the folder whose name starts with or has `last`, best first: the name typed in full,
  // folders before files, by name. Without `last`, the folder itself comes first. Hidden ones only when `last` starts
  // with a dot. Reads the disk: not for the main loop.
  [[nodiscard]] std::vector<FolderEntry> folderEntries(const TypedPath& typed, std::size_t limit);

} // namespace launcher
