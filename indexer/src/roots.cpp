#include "roots.h"

#include <linux/magic.h>
#include <mntent.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <string_view>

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

    struct Mount {
      std::string source;
      std::string type;
    };

    // The mount table by folder; of two mounts on one folder the later one is seen.
    std::map<std::string, Mount> readMounts(const std::filesystem::path& table) {
      std::map<std::string, Mount> mounts;
      if (FILE* file = setmntent(table.c_str(), "re"); file != nullptr) {
        while (const mntent* entry = getmntent(file)) {
          mounts.insert_or_assign(entry->mnt_dir, Mount{.source = entry->mnt_fsname, .type = entry->mnt_type});
        }
        endmntent(file);
      }
      return mounts;
    }

    bool isDrive(const Mount& mount) {
      // The names udisks gives an encrypted drive it unlocked.
      constexpr std::array<std::string_view, 5> kLeftOut{
          "/dev/loop", "/dev/sr", "/dev/mapper/luks-", "/dev/mapper/bitlk-", "/dev/mapper/tcrypt-",
      };
      return mount.source.starts_with("/dev/")
          && std::ranges::none_of(kLeftOut, [&](std::string_view prefix) { return mount.source.starts_with(prefix); });
    }

    // The folders where drives are mounted. A drive mounted in several places (btrfs subvolumes, bind mounts) counts by
    // its shortest path, as in the sidebar of Files: one that is also "/" is no other drive.
    std::vector<std::string> driveFolders(const std::map<std::string, Mount>& mounts) {
      std::map<std::string, std::string> bySource;
      for (const auto& [folder, mount] : mounts) {
        if (isDrive(mount)) {
          const auto [it, added] = bySource.try_emplace(mount.source, folder);
          if (!added && folder.size() < it->second.size()) {
            it->second = folder;
          }
        }
      }
      std::vector<std::string> folders;
      for (auto& [source, folder] : bySource) {
        folders.push_back(std::move(folder));
      }
      return folders;
    }
  } // namespace

  SearchRoots mountedDrives(const std::filesystem::path& top, const std::filesystem::path& mounts) {
    const auto below = [&](const std::filesystem::path& folder, const char* parent) {
      return folder.string().starts_with((top / parent).string() + "/");
    };
    SearchRoots drives;
    for (const std::filesystem::path folder : driveFolders(readMounts(mounts))) {
      const bool forUser = below(folder, "run/media") || (below(folder, "media") && folder.parent_path() != top / "media");
      if ((forUser || below(folder, "media") || below(folder, "mnt")) && access(folder.c_str(), R_OK | X_OK) == 0) {
        (forUser ? drives.opened : drives.kept).push_back(folder);
      }
    }
    std::ranges::sort(drives.kept);
    std::ranges::sort(drives.opened);
    return drives;
  }

  SearchRoots searchRoots(const std::filesystem::path& home, const std::filesystem::path& top,
                          const std::filesystem::path& mounts) {
    const std::map<std::string, Mount> table = readMounts(mounts);
    const SearchRoots drives = mountedDrives(top, mounts);
    std::vector<std::filesystem::path> found = drives.kept;
    for (const std::filesystem::path& parent : {top, top / "mnt", top / "media"}) {
      std::error_code ec;
      for (std::filesystem::directory_iterator it(parent, ec), end; !ec && it != end; it.increment(ec)) {
        const std::filesystem::path& folder = it->path();
        // Not even looked at when it is a network mount: a dead server blocks that too.
        if (const auto mount = table.find(folder.string());
            mount != table.end() && !mount->second.source.starts_with("/dev/") && mount->second.type != "zfs") {
          continue;
        }
        struct stat st {};
        if (!folder.filename().string().starts_with('.') && lstat(folder.c_str(), &st) == 0 && S_ISDIR(st.st_mode)
            && st.st_uid == getuid() && onLocalDrive(folder)) {
          found.push_back(folder);
        }
      }
    }
    std::ranges::sort(found);
    SearchRoots roots{.kept = {home}, .opened = {}};
    for (const std::filesystem::path& folder : found) {
      if (std::ranges::none_of(roots.kept, [&](const auto& root) { return inside(folder, root); })) {
        std::erase_if(roots.kept, [&](const auto& root) { return inside(root, folder); });
        roots.kept.push_back(folder);
      }
    }
    std::ranges::copy_if(drives.opened, std::back_inserter(roots.opened), [&](const auto& folder) {
      return std::ranges::none_of(roots.kept, [&](const auto& root) { return inside(folder, root) || inside(root, folder); });
    });
    return roots;
  }

  std::vector<std::string> ownFolders(const std::filesystem::path& home, const std::filesystem::path& config) {
    std::vector<std::string> out;
    for (const char* name : {"Desktop", "Downloads", "Documents", "Music", "Pictures", "Videos"}) {
      out.push_back((home / name).string());
    }
    // XDG_DOWNLOAD_DIR="$HOME/Hentede filer"
    std::ifstream in(config / "user-dirs.dirs");
    for (std::string line; std::getline(in, line);) {
      const std::size_t from = line.find("=\"");
      const std::size_t to = line.rfind('"');
      if (!line.starts_with("XDG_") || from == std::string::npos || to < from + 2) {
        continue;
      }
      std::string folder = line.substr(from + 2, to - from - 2);
      if (constexpr std::string_view kHome = "$HOME"; folder.starts_with(kHome)) {
        folder.replace(0, kHome.size(), home.string());
      }
      while (folder.size() > 1 && folder.ends_with('/')) {
        folder.pop_back();
      }
      out.push_back(std::move(folder));
    }
    return out;
  }

} // namespace andromeda::index
