#pragma once

#include "protocols/ipc_channel.h"

#include <sys/types.h>

#include <compare>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace andromeda::index {

  struct DiskEntry {
    std::string name;
    std::int64_t mtime = 0; // nanoseconds since the epoch
    std::int64_t size = 0;  // 0 for folders
    std::int64_t ctime = 0;
    bool isDir = false;
  };

  // What is at a path now.
  struct DiskState {
    enum class Kind : std::uint8_t {
      None, // nothing, nothing this user can reach, or neither a file nor a folder
      File,
      Folder,
      Covered, // another file system is mounted over it
    };
    Kind kind = Kind::None;
    std::int64_t mtime = 0; // nanoseconds since the epoch
    std::int64_t size = 0;  // 0 for folders
    std::int64_t ctime = 0;
  };

  // Opens path (root itself or below it) as O_PATH plus `flags`. It follows no link and enters no other file system, so it
  // never waits for the server of a network folder; errno is EXDEV for a path behind one. A mount that shows another
  // folder of the root's own file system (a bind mount) is entered.
  [[nodiscard]] ipc::Fd openBelow(const std::string& root, const std::string& path, int flags = 0);
  [[nodiscard]] DiskState stateOf(const ipc::Fd& file); // right after openBelow(): reads errno for a failed one
  [[nodiscard]] DiskState stateIn(const ipc::Fd& folder, const std::string& name);

  // True for the folder itself too.
  [[nodiscard]] bool isBelow(std::string_view path, std::string_view folder);

  struct InnerMount {
    std::string path;
    std::string shows; // differs when another mount is at the path
    auto operator<=>(const InnerMount&) const = default;
  };
  // The mounts below root that openBelow() may enter, sorted.
  [[nodiscard]] std::vector<InnerMount> mountsBelow(const std::string& root);

  enum class FolderRead : std::uint8_t {
    Ok,
    Skipped, // holds a marker (.nomedia, CACHEDIR.TAG, ...) or is a linked git worktree: nothing below it is indexed
    Repo,    // holds .git: a repository, whose entries are indexed unless it also holds a skip marker
    Missing, // gone or unreadable
  };

  // Reads one folder with every skip rule applied: hidden entries, generated folders, markers (ignored when
  // isRoot), the system folders of a root that holds an operating system, symlinks, special files, the temporary
  // folders (/tmp and /var/tmp may also be reached through the drive that holds them) and folders on another filesystem
  // than `device`.
  FolderRead readFolder(const std::string& path, bool isRoot, dev_t device, std::vector<DiskEntry>& out);

  // Modification time of a path in nanoseconds, or nullopt-like -1 when it cannot be read.
  [[nodiscard]] std::int64_t mtimeOf(const std::string& path);

} // namespace andromeda::index
