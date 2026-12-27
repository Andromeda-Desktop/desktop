#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace andromeda::index {

  // poll() reports POLLPRI on it when a drive is mounted or unmounted.
  inline constexpr const char* kMountTable = "/proc/self/mounts";

  struct SearchRoots {
    // The home folder, then each folder directly below "/", /mnt and /media that this user owns and that lies on a
    // local drive, and each drive mounted below /mnt or as /media/<drive>.
    std::vector<std::filesystem::path> kept;
    // The drives opened from Files or another file manager, mounted for one user: /run/media/<user>/<drive> and
    // /media/<user>/<drive>. They come and go.
    std::vector<std::filesystem::path> opened;
  };

  // The drives among them, from the mount table. A drive counts when this user can read it, whoever owns it. Network,
  // phone and vault mounts, discs and disk images are left out, and so is an encrypted drive that was opened: its file
  // names would be written to the home folder.
  [[nodiscard]] SearchRoots mountedDrives(const std::filesystem::path& top = "/",
                                          const std::filesystem::path& mounts = kMountTable);

  // What "This PC" covers. A folder inside another one on the same drive is left out: its files are found there.
  [[nodiscard]] SearchRoots searchRoots(const std::filesystem::path& home, const std::filesystem::path& top = "/",
                                        const std::filesystem::path& mounts = kMountTable);

  // Desktop, Downloads, Documents and the like, by the names they have here: those user-dirs.dirs in `config` lists.
  [[nodiscard]] std::vector<std::string> ownFolders(const std::filesystem::path& home, const std::filesystem::path& config);

} // namespace andromeda::index
