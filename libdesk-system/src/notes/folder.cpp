#include "notes/folder.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <dirent.h>
#include <fcntl.h>
#include <memory>
#include <sys/file.h>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>

namespace desk::notes {

  namespace {

    FileStamp stampOf(const struct stat& info) {
      const auto nanoseconds = [](const timespec& time) {
        return static_cast<std::int64_t>(time.tv_sec) * 1'000'000'000 + time.tv_nsec;
      };
      return {
          nanoseconds(info.st_mtim), nanoseconds(info.st_ctim), static_cast<std::uint64_t>(info.st_size),
          static_cast<std::uint64_t>(info.st_ino), static_cast<std::uint64_t>(info.st_dev)
      };
    }

    Failure openFailure(int error) {
      if (error == ENOENT) {
        return Failure::Missing;
      }
      return error == ELOOP || error == ENOTDIR ? Failure::Outside : Failure::Io;
    }

  } // namespace

  Fd::~Fd() {
    if (m_fd >= 0) {
      ::close(m_fd);
    }
  }

  std::expected<Folder, Failure>
  Folder::open(const std::filesystem::path& root, const std::filesystem::path& relative, bool create) {
    // The Notes folder itself may be a symlink: that is where the user keeps it.
    Fd fd{::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    if (!fd && errno == ENOENT && create) {
      std::error_code error;
      std::filesystem::create_directories(root, error);
      fd = Fd{::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    }
    if (!fd) {
      return std::unexpected(errno == ENOENT ? Failure::Missing : Failure::Io);
    }
    for (const auto& component : relative) {
      constexpr int flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
      Fd next{::openat(fd.get(), component.c_str(), flags)};
      if (!next && errno == ENOENT && create) {
        if (::mkdirat(fd.get(), component.c_str(), 0777) != 0 && errno != EEXIST) {
          return std::unexpected(Failure::Io);
        }
        next = Fd{::openat(fd.get(), component.c_str(), flags)};
      }
      if (!next) {
        return std::unexpected(openFailure(errno));
      }
      fd = std::move(next);
    }
    return Folder(std::move(fd), relative);
  }

  std::filesystem::path Folder::pathOf(std::string_view name) const {
    return std::filesystem::path("/proc/self/fd") / std::to_string(m_fd.get()) / name;
  }

  std::expected<FileData, Failure> Folder::read(const std::string& name) const {
    // Non-blocking, so a FIFO named like a note does not hang the worker.
    const Fd file{::openat(m_fd.get(), name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC)};
    if (!file) {
      return std::unexpected(openFailure(errno));
    }
    struct stat info {};
    if (::fstat(file.get(), &info) != 0) {
      return std::unexpected(Failure::Io);
    }
    if (!S_ISREG(info.st_mode)) {
      return std::unexpected(Failure::Outside);
    }
    FileData data{{}, stampOf(info), static_cast<unsigned>(info.st_mode) & 0777U};
    data.text.resize(std::min(static_cast<std::size_t>(info.st_size), kMaxReadBytes));
    std::size_t done = 0;
    while (done < data.text.size()) {
      const ssize_t count = ::read(file.get(), data.text.data() + done, data.text.size() - done);
      if (count > 0) {
        done += static_cast<std::size_t>(count);
      } else if (count == 0) {
        break;
      } else if (errno != EINTR) {
        return std::unexpected(Failure::Io);
      }
    }
    data.text.resize(done);
    return data;
  }

  std::expected<FileStamp, Failure> Folder::stamp(const std::string& name) const {
    struct stat info {};
    if (::fstatat(m_fd.get(), name.c_str(), &info, AT_SYMLINK_NOFOLLOW) != 0) {
      return std::unexpected(openFailure(errno));
    }
    if (!S_ISREG(info.st_mode)) {
      return std::unexpected(Failure::Outside);
    }
    return stampOf(info);
  }

  std::vector<FolderEntry> Folder::entries() const {
    std::vector<FolderEntry> found;
    const int copy = ::openat(m_fd.get(), ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (copy < 0) {
      return found;
    }
    const std::unique_ptr<DIR, int (*)(DIR*)> stream(::fdopendir(copy), ::closedir);
    if (!stream) {
      ::close(copy);
      return found;
    }
    while (const dirent* entry = ::readdir(stream.get())) {
      const std::string_view name = entry->d_name;
      if (name == "." || name == "..") {
        continue;
      }
      unsigned char type = entry->d_type;
      if (type == DT_UNKNOWN) {
        struct stat info {};
        if (::fstatat(m_fd.get(), entry->d_name, &info, AT_SYMLINK_NOFOLLOW) == 0) {
          type = S_ISDIR(info.st_mode) ? DT_DIR : S_ISREG(info.st_mode) ? DT_REG : DT_UNKNOWN;
        }
      }
      if (type == DT_DIR || type == DT_REG) {
        found.push_back({std::string(name), type == DT_DIR});
      }
    }
    return found;
  }

  void Folder::sync() const { (void)::fsync(m_fd.get()); }

  std::expected<Fd, Failure> lockFolder(const Folder& folder) {
    constexpr const char* kLockName = ".lock";
    while (true) {
      Fd lock{::openat(folder.fd(), kLockName, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0666)};
      if (!lock) {
        return std::unexpected(openFailure(errno));
      }
      int result = 0;
      while ((result = ::flock(lock.get(), LOCK_EX)) != 0 && errno == EINTR) {
      }
      if (result != 0) {
        return std::unexpected(Failure::Io);
      }
      // Someone may have removed the file while we waited; the lock then guards nothing.
      struct stat held {};
      struct stat named {};
      if (::fstat(lock.get(), &held) != 0) {
        return std::unexpected(Failure::Io);
      }
      if (::fstatat(folder.fd(), kLockName, &named, AT_SYMLINK_NOFOLLOW) == 0 && held.st_ino == named.st_ino) {
        return lock;
      }
    }
  }

  bool isNoteName(std::string_view name) { return name.size() > 3 && name.front() != '.' && name.ends_with(".md"); }

  bool withoutFlag(int error) { return error == EINVAL || error == ENOSYS || error == EOPNOTSUPP; }

  int renameNew(const Folder& from, const std::string& name, const Folder& to, const std::string& target) {
    if (::renameat2(from.fd(), name.c_str(), to.fd(), target.c_str(), RENAME_NOREPLACE) == 0) {
      return 0;
    }
    if (!withoutFlag(errno)) {
      return errno;
    }
    // A filesystem without the flag: the folder lock still keeps our own writers apart.
    struct stat info {};
    if (::fstatat(to.fd(), target.c_str(), &info, AT_SYMLINK_NOFOLLOW) == 0) {
      return EEXIST;
    }
    if (errno != ENOENT) {
      return errno;
    }
    return ::renameat(from.fd(), name.c_str(), to.fd(), target.c_str()) == 0 ? 0 : errno;
  }

  std::vector<std::filesystem::path> noteFolders(const std::filesystem::path& root) {
    std::vector<std::filesystem::path> found;
    const auto add = [&](const std::filesystem::path& parent) {
      const auto folder = Folder::open(root, parent, false);
      if (!folder) {
        return;
      }
      found.push_back(parent);
      for (const FolderEntry& entry : folder->entries()) {
        if (entry.folder && !entry.name.starts_with('.')) {
          found.push_back(parent / entry.name);
        }
      }
    };
    add({});
    add(kDeletedFolder);
    return found;
  }

} // namespace desk::notes
