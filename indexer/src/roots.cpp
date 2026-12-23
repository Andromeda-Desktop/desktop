#include "roots.h"

#include <linux/magic.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>

namespace andromeda::index {

  namespace {
    // Drive file systems by statfs type. Network and FUSE mounts (a phone, a share) are absent: a dead server blocks
    // every read. Those without a name in linux/magic.h: bcachefs, NTFS, ZFS.
    bool onLocalDrive(const std::filesystem::path& folder) {
      constexpr std::array<std::uint64_t, 9> kDrives{
          BTRFS_SUPER_MAGIC, EXT4_SUPER_MAGIC, XFS_SUPER_MAGIC, F2FS_SUPER_MAGIC, MSDOS_SUPER_MAGIC,
          EXFAT_SUPER_MAGIC, 0xca451a4e,       0x7366746e,      0x2fc12fc1,
      };
      struct statfs fs {};
      return statfs(folder.c_str(), &fs) == 0 && std::ranges::contains(kDrives, static_cast<std::uint64_t>(fs.f_type));
    }

    bool inside(const std::filesystem::path& folder, const std::filesystem::path& root) {
      struct stat a {};
      struct stat b {};
      const std::string prefix = root.string() + "/";
      return folder == root
          || (folder.string().starts_with(prefix) && stat(folder.c_str(), &a) == 0 && stat(root.c_str(), &b) == 0
              && a.st_dev == b.st_dev);
    }
  } // namespace

  std::vector<std::filesystem::path> searchRoots(const std::filesystem::path& home, const std::filesystem::path& top) {
    std::vector<std::filesystem::path> found;
    for (const std::filesystem::path& parent : {top, top / "mnt", top / "media"}) {
      std::error_code ec;
      for (std::filesystem::directory_iterator it(parent, ec), end; !ec && it != end; it.increment(ec)) {
        const std::filesystem::path& folder = it->path();
        struct stat st {};
        if (!folder.filename().string().starts_with('.') && lstat(folder.c_str(), &st) == 0 && S_ISDIR(st.st_mode)
            && st.st_uid == getuid() && onLocalDrive(folder)) {
          found.push_back(folder);
        }
      }
    }
    std::ranges::sort(found);
    std::vector<std::filesystem::path> roots{home};
    for (const std::filesystem::path& folder : found) {
      if (std::ranges::none_of(roots, [&](const auto& root) { return inside(folder, root); })) {
        std::erase_if(roots, [&](const auto& root) { return inside(root, folder); });
        roots.push_back(folder);
      }
    }
    return roots;
  }

} // namespace andromeda::index
