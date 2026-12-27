#include "folder_reader.h"

#include "skip_rules.h"

#include <dirent.h>
#include <fcntl.h>
#include <linux/openat2.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <filesystem>
#include <memory>
#include <mutex>
#include <span>
#include <sstream>
#include <string_view>
#include <utility>

namespace andromeda::index {

  namespace {
    std::int64_t nanos(const struct timespec& t) { return t.tv_sec * 1'000'000'000LL + t.tv_nsec; }

    struct Mount {
      std::string id;
      std::string parent; // the mount it lies on
      std::string device; // the file system; st_dev tells the subvolumes of btrfs apart too
      std::string source; // the folder of that file system
      std::string point;
    };
    using MountTable = std::vector<Mount>;

    // Spaces and the like are written as \ and three octal digits.
    std::string unescaped(std::string_view text) {
      std::string out;
      for (std::size_t i = 0; i < text.size(); ++i) {
        int code = 0;
        if (text[i] == '\\' && i + 3 < text.size() && std::from_chars(&text[i + 1], &text[i + 1] + 3, code, 8).ec == std::errc{}) {
          out += static_cast<char>(code);
          i += 3;
        } else {
          out += text[i];
        }
      }
      return out;
    }

    // The mounts this process sees. Reading them asks no file system. They are read again after a mount or unmount, and
    // with `again`: a folder above a mount that is renamed is not reported.
    std::shared_ptr<const MountTable> mountTable(bool again = false) {
      static std::mutex mutex;
      static const ipc::Fd file(open("/proc/self/mountinfo", O_RDONLY | O_CLOEXEC));
      static std::shared_ptr<const MountTable> table;
      const std::lock_guard lock(mutex);
      pollfd changed{.fd = file.get(), .events = POLLPRI, .revents = 0};
      if (poll(&changed, 1, 0) == 0 && table && !again) {
        return table;
      }
      std::string text;
      std::array<char, 4096> part{};
      lseek(file.get(), 0, SEEK_SET);
      for (ssize_t n = 0; (n = read(file.get(), part.data(), part.size())) > 0;) {
        text.append(part.data(), static_cast<std::size_t>(n));
      }
      auto mounts = std::make_shared<MountTable>();
      std::istringstream lines(text);
      for (std::string line; std::getline(lines, line);) {
        std::istringstream fields(line);
        Mount mount;
        if (fields >> mount.id >> mount.parent >> mount.device >> mount.source >> mount.point) {
          mount.point = unescaped(mount.point);
          mounts->push_back(std::move(mount));
        }
      }
      table = std::move(mounts);
      return table;
    }

    // An open folder: its path without links, and its mount.
    struct Place {
      std::string path;
      const Mount* mount = nullptr;
    };

    Place placeOf(int folder, const MountTable& table) {
      struct statx info {};
      if (statx(folder, "", AT_EMPTY_PATH | AT_STATX_DONT_SYNC, STATX_MNT_ID, &info) != 0) {
        return {};
      }
      const auto mount = std::ranges::find(table, std::to_string(info.stx_mnt_id), &Mount::id);
      std::error_code ec;
      return {.path = std::filesystem::read_symlink("/proc/self/fd/" + std::to_string(folder), ec).string(),
              .mount = mount == table.end() ? nullptr : &*mount};
    }

    // The mounts a walk from `from` to `path` goes through. Of several on one folder only the last is seen.
    std::vector<const Mount*> mountsBetween(const Mount& from, const std::string& path, const MountTable& table) {
      std::vector<const Mount*> out;
      const Mount* at = &from;
      for (std::size_t i = 0; i < table.size(); ++i) {
        const Mount* next = nullptr;
        for (const Mount& mount : table) {
          // Of two on the same mount, the one nearer to the root was made later and hides the other.
          if (mount.parent == at->id && mount.id != at->id && isBelow(path, mount.point)
              && (next == nullptr || mount.point.size() < next->point.size())) {
            next = &mount;
          }
        }
        if (next == nullptr) {
          break;
        }
        if (!out.empty() && out.back()->point == next->point) {
          out.pop_back();
        }
        out.push_back(next);
        at = next;
      }
      return out;
    }

    ipc::Fd openPath(int folder, const std::string& path, int flags, std::uint64_t resolve) {
      open_how how{};
      how.flags = static_cast<std::uint64_t>(O_PATH | O_NOFOLLOW | O_CLOEXEC | flags);
      how.resolve = resolve | RESOLVE_NO_SYMLINKS;
      return ipc::Fd(static_cast<int>(syscall(SYS_openat2, folder, path.c_str(), &how, sizeof(how))));
    }

    // For a path behind a mount: opens it when every mount on the way shows the same file system as the folder.
    ipc::Fd openAcross(int folder, const std::string& path, int flags) {
      struct stat own {};
      if (fstat(folder, &own) != 0) {
        return {};
      }
      for (const bool again : {false, true}) {
        const auto table = mountTable(again);
        const Place from = placeOf(folder, *table);
        if (from.mount == nullptr) {
          continue;
        }
        const std::string full = path == "." ? from.path : (from.path == "/" ? "" : from.path) + "/" + path;
        const std::vector<const Mount*> mounts = mountsBetween(*from.mount, full, *table);
        if (mounts.empty()) {
          continue;
        }
        // Checked for all before the first is opened: a server may be behind any of them.
        if (std::ranges::any_of(mounts, [&](const Mount* mount) { return mount->device != from.mount->device; })) {
          break;
        }
        ipc::Fd at;
        for (const Mount* mount : mounts) {
          struct stat st {};
          at = openPath(AT_FDCWD, mount->point, 0, 0);
          if (!at || fstat(at.get(), &st) != 0) {
            return {};
          }
          if (st.st_dev != own.st_dev) {
            errno = EXDEV;
            return {};
          }
        }
        const std::size_t rest = full.find_first_not_of('/', mounts.back()->point.size());
        if (rest == std::string::npos && flags == 0) {
          return at; // may be a file
        }
        return openPath(at.get(), rest == std::string::npos ? "." : full.substr(rest), flags, RESOLVE_NO_XDEV);
      }
      errno = EXDEV;
      return {};
    }

    ipc::Fd openInside(int folder, const std::string& path, int flags) {
      ipc::Fd file = openPath(folder, path, flags, RESOLVE_NO_XDEV);
      return file || errno != EXDEV ? std::move(file) : openAcross(folder, path, flags);
    }

    DiskState stateFrom(const struct stat& st) {
      const bool folder = S_ISDIR(st.st_mode);
      if (!folder && !S_ISREG(st.st_mode)) {
        return {};
      }
      return {.kind = folder ? DiskState::Kind::Folder : DiskState::Kind::File, .mtime = nanos(st.st_mtim),
              .size = folder ? 0 : static_cast<std::int64_t>(st.st_size), .ctime = nanos(st.st_ctim)};
    }

    // A linked worktree repeats the files of its repository; its .git is a file naming <repository>/.git/worktrees/<name>.
    bool linkedWorktree(int folder) {
      const int fd = openat(folder, std::string(kRepoMarker).c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
      if (fd < 0) {
        return false;
      }
      std::array<char, 4096> text{};
      const ssize_t n = read(fd, text.data(), text.size()); // a folder gives EISDIR
      close(fd);
      return n > 0 && std::string_view(text.data(), static_cast<std::size_t>(n)).contains("/worktrees/");
    }

    // A drive that holds an operating system (a second system's partition): its programs are not the user's files. The
    // names below such a root, or empty.
    std::span<const std::string_view> systemFolders(int root) {
      static constexpr std::array<std::string_view, 6> kWindows{
          "Windows", "Program Files", "Program Files (x86)", "ProgramData", "Recovery", "PerfLogs",
      };
      static constexpr std::array<std::string_view, 16> kUnix{
          "bin", "boot", "dev", "etc", "lib", "lib32", "lib64", "opt", "proc", "run", "sbin", "snap", "sys", "tmp", "usr", "var",
      };
      if (faccessat(root, "Windows/System32", F_OK, 0) == 0) {
        return kWindows;
      }
      if (faccessat(root, "etc/fstab", F_OK, 0) == 0 && faccessat(root, "usr/bin", F_OK, 0) == 0) {
        return kUnix;
      }
      return {};
    }

    bool temporaryFolder(const struct stat& st) {
      static const std::vector<std::pair<dev_t, ino_t>> kFolders = [] {
        std::vector<std::pair<dev_t, ino_t>> out;
        for (const char* path : {"/tmp", "/var/tmp"}) {
          struct stat folder {};
          if (stat(path, &folder) == 0) {
            out.emplace_back(folder.st_dev, folder.st_ino);
          }
        }
        return out;
      }();
      return std::ranges::contains(kFolders, std::pair(st.st_dev, st.st_ino));
    }
  } // namespace

  ipc::Fd openBelow(const std::string& root, const std::string& path, int flags) {
    const ipc::Fd top(open(root.c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC));
    if (!top) {
      return {};
    }
    const std::size_t rest = path.find_first_not_of('/', root.size());
    return openInside(top.get(), rest == std::string::npos ? "." : path.substr(rest), flags);
  }

  bool isBelow(std::string_view path, std::string_view folder) {
    return path.starts_with(folder) && (path.size() == folder.size() || folder.ends_with('/') || path[folder.size()] == '/');
  }

  std::vector<InnerMount> mountsBelow(const std::string& root) {
    std::vector<InnerMount> out;
    const ipc::Fd top(open(root.c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC));
    const auto table = mountTable();
    const Place from = top ? placeOf(top.get(), *table) : Place{};
    if (from.mount == nullptr) {
      return out;
    }
    for (const Mount& mount : *table) {
      if (mount.device == from.mount->device && mount.point != from.path && isBelow(mount.point, from.path)) {
        const std::size_t rest = mount.point.find_first_not_of('/', from.path.size());
        out.push_back({.path = (std::filesystem::path(root) / mount.point.substr(rest)).string(), .shows = mount.id + " " + mount.source});
      }
    }
    std::ranges::sort(out);
    return out;
  }

  DiskState stateOf(const ipc::Fd& file) {
    if (!file) {
      return {.kind = errno == EXDEV ? DiskState::Kind::Covered : DiskState::Kind::None};
    }
    struct stat st {};
    return fstat(file.get(), &st) == 0 ? stateFrom(st) : DiskState{};
  }

  DiskState stateIn(const ipc::Fd& folder, const std::string& name) {
    struct stat st {};
    return fstatat(folder.get(), name.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0 ? stateFrom(st) : DiskState{};
  }

  FolderRead readFolder(const std::string& path, bool isRoot, dev_t device, std::vector<DiskEntry>& out) {
    out.clear();
    const int fd = open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
      return FolderRead::Missing;
    }
    DIR* stream = fdopendir(fd);
    if (stream == nullptr) {
      close(fd);
      return FolderRead::Missing;
    }
    struct Name {
      std::string text;
      bool isFile; // as the folder says; some file systems do not
    };
    std::vector<Name> names;
    bool repo = false;
    while (const dirent* e = readdir(stream)) {
      const std::string_view name = e->d_name;
      if (name == "." || name == "..") {
        continue;
      }
      if (!isRoot && name == kRepoMarker) {
        if (linkedWorktree(fd)) {
          closedir(stream);
          return FolderRead::Skipped;
        }
        repo = true;
        continue;
      }
      if (!isRoot && skipMarkerName(name)) {
        // One probe instead of reading on: a cache or build folder can hold 100k entries.
        const bool isRepo = repo || faccessat(fd, std::string(kRepoMarker).c_str(), F_OK, AT_SYMLINK_NOFOLLOW) == 0;
        const bool copy = isRepo && linkedWorktree(fd);
        closedir(stream);
        return isRepo && !copy ? FolderRead::Repo : FolderRead::Skipped;
      }
      if (!hiddenName(name)) {
        names.emplace_back(std::string(name), e->d_type == DT_REG);
      }
    }
    const std::span<const std::string_view> system = isRoot ? systemFolders(fd) : std::span<const std::string_view>{};
    for (auto& [name, isFile] : names) {
      struct stat st {};
      ipc::Fd entry;
      // A folder is opened without entering another file system: asking a share whose server is gone for its state blocks.
      if (isFile ? fstatat(fd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0
                 : !(entry = openInside(fd, name, 0)) || fstat(entry.get(), &st) != 0) {
        if (errno == EACCES) { // a folder that lists its names only
          closedir(stream);
          out.clear();
          return FolderRead::Missing;
        }
        continue;
      }
      const bool isDir = S_ISDIR(st.st_mode);
      // Go's module store, <GOPATH>/pkg/mod, has no marker of its own; a project's own pkg/mod holds no cache/download.
      if (isDir && name == "mod" && path.ends_with("/pkg") && faccessat(fd, "mod/cache/download", F_OK, 0) == 0) {
        continue;
      }
      // The programs' own data in a Windows user folder.
      if (isDir && name == "AppData" && faccessat(fd, "NTUSER.DAT", F_OK, 0) == 0) {
        continue;
      }
      // Another filesystem below the root is a mount (phone, network share, removable drive): never crossed.
      if ((!isDir && !S_ISREG(st.st_mode))
          || (isDir && (skipFolderName(name) || std::ranges::contains(system, name) || st.st_dev != device || temporaryFolder(st)))) {
        continue;
      }
      out.push_back({.name = std::move(name), .mtime = nanos(st.st_mtim), .size = isDir ? 0 : static_cast<std::int64_t>(st.st_size),
                     .ctime = nanos(st.st_ctim), .isDir = isDir});
    }
    closedir(stream);
    return repo ? FolderRead::Repo : FolderRead::Ok;
  }

  std::int64_t mtimeOf(const std::string& path) {
    struct stat st {};
    return stat(path.c_str(), &st) == 0 ? nanos(st.st_mtim) : -1;
  }

} // namespace andromeda::index
