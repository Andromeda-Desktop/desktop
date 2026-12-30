#include "os.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <format>
#include <poll.h>
#include <pthread.h>
#include <string>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

namespace andromeda::os {

  namespace {

    bool writeAll(int fd, std::string_view text) {
      std::size_t done = 0;
      while (done < text.size()) {
        const ssize_t n = ::write(fd, text.data() + done, text.size() - done);
        if (n < 0 && errno == EINTR) {
          continue;
        }
        if (n <= 0) {
          return false;
        }
        done += static_cast<std::size_t>(n);
      }
      return true;
    }

  } // namespace

  long processId() { return ::getpid(); }

  std::tm localTime(std::time_t time) {
    std::tm tm{};
    localtime_r(&time, &tm);
    return tm;
  }

  // A child shares stderr's file description, so it cannot be set O_NONBLOCK.
  bool stderrWritable() {
    pollfd fd{.fd = STDERR_FILENO, .events = POLLOUT, .revents = 0};
    return ::poll(&fd, 1, 0) == 1 && (fd.revents & POLLOUT) != 0;
  }

  void writeStderr(std::string_view text) { (void)!::write(STDERR_FILENO, text.data(), text.size()); }

  bool stderrIsJournal() {
    const char* stream = std::getenv("JOURNAL_STREAM");
    struct stat st{};
    return stream != nullptr && fstat(STDERR_FILENO, &st) == 0
        && std::format("{}:{}", st.st_dev, st.st_ino) == stream;
  }

  void redirectStdioIfTty(const std::filesystem::path& dir) {
    const bool stdoutIsTty = isatty(STDOUT_FILENO) != 0;
    const bool stderrIsTty = isatty(STDERR_FILENO) != 0;
    if (!stdoutIsTty && !stderrIsTty) {
      return;
    }
    int fd = -1;
    if (!dir.empty()) {
      fd = ::open((dir / "andromeda-stderr.log").c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
    }
    if (fd < 0) {
      fd = ::open("/dev/null", O_WRONLY | O_CLOEXEC);
    }
    if (fd < 0) {
      return;
    }
    // dup2 clears O_CLOEXEC on the target, so spawned children inherit the redirect instead of the TTY.
    if (stdoutIsTty) {
      (void)::dup2(fd, STDOUT_FILENO);
    }
    if (stderrIsTty) {
      (void)::dup2(fd, STDERR_FILENO);
    }
    ::close(fd);
  }

  // A thread inherits the mask: with signals unblocked it would take a signal's default action (main may not have
  // blocked SIGINT/SIGTERM for its signalfd yet) and kill the process.
  std::thread startThreadSignalsBlocked(void (*fn)()) {
    sigset_t all;
    sigset_t previous;
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, &previous);
    std::thread thread(fn);
    pthread_sigmask(SIG_SETMASK, &previous, nullptr);
    return thread;
  }

  void atFork(void (*prepare)(), void (*parent)(), void (*child)()) { (void)pthread_atfork(prepare, parent, child); }

  std::FILE* openAppend(const std::filesystem::path& path) { return std::fopen(path.c_str(), "ae"); }

  void syncToDisk(std::FILE* file) { (void)::fsync(::fileno(file)); }

  namespace {
    bool syncFd(int fd) {
      while (::fsync(fd) != 0) {
        if (errno != EINTR) {
          return errno == EINVAL || errno == ENOSYS || errno == ENOTSUP;
        }
      }
      return true;
    }
  } // namespace

  bool syncPath(const std::filesystem::path& path) {
    const int fd = ::open(path.empty() ? "." : path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
      return errno == EACCES; // a folder can be writable and not readable
    }
    const bool ok = syncFd(fd);
    ::close(fd);
    return ok;
  }

  bool makeDirectory(const std::filesystem::path& dir, unsigned mode) {
    return ::mkdir(dir.c_str(), static_cast<mode_t>(mode)) == 0 || errno == EEXIST;
  }

  std::optional<std::filesystem::path> resolveTarget(const std::filesystem::path& path) {
    if (path.empty()) {
      return std::nullopt;
    }
    std::filesystem::path target = path;
    // The kernel's own limit on the links of one lookup.
    for (int links = 0; links <= 40; ++links) {
      struct stat st{};
      if (::lstat(target.c_str(), &st) != 0) {
        return errno == ENOENT ? std::optional(target) : std::nullopt;
      }
      if (!S_ISLNK(st.st_mode)) {
        return target;
      }
      // stat follows as an open would, so it refuses a loop and a link the kernel protects (a shared folder's).
      if (::stat(target.c_str(), &st) != 0 && errno != ENOENT) {
        return std::nullopt;
      }
      std::error_code error;
      const std::filesystem::path to = std::filesystem::read_symlink(target, error);
      if (error) {
        return std::nullopt;
      }
      // Not normalised: ".." after a linked folder means what the kernel makes of it.
      target = to.is_absolute() ? to : target.parent_path() / to;
    }
    return std::nullopt;
  }

  namespace {
#ifdef __APPLE__
    constexpr int kNoAttribute = ENOATTR;
    ssize_t listAttributes(int fd, char* names, std::size_t size) { return ::flistxattr(fd, names, size, 0); }
    ssize_t getAttribute(int fd, const char* name, void* value, std::size_t size) {
      return ::fgetxattr(fd, name, value, size, 0, 0);
    }
    bool setAttribute(int fd, const char* name, const void* value, std::size_t size) {
      return ::fsetxattr(fd, name, value, size, 0, 0) == 0;
    }
    bool removeAccessList(int /*fd*/) { return true; }
#else
    constexpr int kNoAttribute = ENODATA;
    ssize_t listAttributes(int fd, char* names, std::size_t size) { return ::flistxattr(fd, names, size); }
    ssize_t getAttribute(int fd, const char* name, void* value, std::size_t size) {
      return ::fgetxattr(fd, name, value, size);
    }
    bool setAttribute(int fd, const char* name, const void* value, std::size_t size) {
      return ::fsetxattr(fd, name, value, size, 0) == 0;
    }
    bool removeAccessList(int fd) {
      return ::fremovexattr(fd, "system.posix_acl_access") == 0 || errno == ENODATA || errno == ENOTSUP;
    }
#endif
  } // namespace

  bool copyAttributes(int from, int to, bool accessList) {
    const ssize_t length = listAttributes(from, nullptr, 0);
    if (length < 0 && errno != ENOTSUP) {
      return false;
    }
    std::string names(static_cast<std::size_t>(std::max<ssize_t>(length, 0)), '\0');
    const ssize_t listed = names.empty() ? 0 : listAttributes(from, names.data(), names.size());
    if (listed < 0) {
      return false;
    }
    bool copiedList = false;
    std::string value;
    for (std::size_t at = 0; at < static_cast<std::size_t>(listed);) {
      const char* name = names.c_str() + at;
      const std::string_view key = name;
      at += key.size() + 1;
      const bool isList = key.starts_with("system.posix_acl_");
      if (!key.starts_with("user.") && !(isList && accessList)) {
        continue;
      }
      const ssize_t size = getAttribute(from, name, nullptr, 0);
      if (size < 0) {
        if (errno == kNoAttribute) {
          continue;
        }
        return false;
      }
      value.resize(static_cast<std::size_t>(size));
      const ssize_t read = getAttribute(from, name, value.data(), value.size());
      if (read < 0 || !setAttribute(to, name, value.data(), static_cast<std::size_t>(read))) {
        return false;
      }
      copiedList = copiedList || isList;
    }
    // A folder's default list reaches a new file, and may admit who the old file did not.
    return !accessList || copiedList || removeAccessList(to);
  }

  namespace {
    struct OwnedFd {
      int value = -1;
      ~OwnedFd() {
        if (value >= 0) {
          ::close(value);
        }
      }
    };

    // Removes the temporary unless it took the file's place.
    struct Temporary {
      const std::filesystem::path& path;
      bool published = false;
      ~Temporary() {
        if (!published) {
          ::unlink(path.c_str());
        }
      }
    };

    bool takeGroup(int fd, gid_t group) {
      struct stat st{};
      return ::fstat(fd, &st) == 0 && (st.st_gid == group || ::fchown(fd, static_cast<uid_t>(-1), group) == 0);
    }

    // For a file this process just created, these three say that the file system keeps no modes.
    bool setMode(int fd, mode_t mode) {
      return ::fchmod(fd, mode) == 0 || errno == EPERM || errno == ENOTSUP || errno == ENOSYS;
    }
  } // namespace

  bool writeAndReplace(const std::filesystem::path& temporary, const std::filesystem::path& path,
                       std::initializer_list<std::string_view> parts, std::optional<unsigned> fileMode, bool synced,
                       const std::function<bool(const std::filesystem::path&)>& mayReplace) {
    struct stat old{};
    OwnedFd source; // open while the file at path hands on what it has
    bool fresh = ::lstat(path.c_str(), &old) != 0;
    if (fresh) {
      if (errno != ENOENT) {
        return false;
      }
    } else if (!S_ISREG(old.st_mode)) {
      return false; // a device or a pipe is never turned into a file
    } else if (old.st_uid == ::geteuid()) {
      source.value = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
      if (source.value < 0) {
        if (errno != ENOENT) {
          return false;
        }
        fresh = true;
      } else if (::fstat(source.value, &old) != 0 || !S_ISREG(old.st_mode) || old.st_uid != ::geteuid()) {
        return false;
      }
    }
    const bool handOn = source.value >= 0;

    // Private until it has its mode, when that may be narrower than the umask's.
    const OwnedFd file{::open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW,
                              static_cast<mode_t>(handOn || fileMode ? 0600 : 0666))};
    if (file.value < 0) {
      return false;
    }
    Temporary staged{temporary};
    const int fd = file.value;
    // Held until close: removeIfUnheld in another process leaves a locked temporary alone.
    ::flock(fd, LOCK_EX);
    if (!std::ranges::all_of(parts, [fd](std::string_view part) { return writeAll(fd, part); })) {
      return false;
    }
    // The mode goes last: setting a user.* attribute needs a writable file.
    if (handOn && (!takeGroup(fd, old.st_gid) || !copyAttributes(source.value, fd, !fileMode))) {
      return false;
    }
    if ((fileMode || handOn) && !setMode(fd, static_cast<mode_t>((fileMode ? *fileMode : old.st_mode) & 0777U))) {
      return false;
    }
    if (synced && !syncFd(fd)) {
      return false;
    }
    // NFS and FUSE report a failed write-back at close; closing a duplicate asks while the lock stays held.
    if (::close(::fcntl(fd, F_DUPFD_CLOEXEC, 0)) != 0) {
      return false;
    }
    if (mayReplace && !mayReplace(path)) {
      return false;
    }
    // rename is atomic: a crash mid-write keeps the previous file.
    if (::rename(temporary.c_str(), path.c_str()) != 0) {
      return false;
    }
    staged.published = true;
    // Power loss after a replacing rename leaves one of two whole files; a new name can go missing.
    return !synced || !fresh || syncPath(path.parent_path());
  }

  bool exchangeExisting(const std::filesystem::path& a, const std::filesystem::path& b) {
#if defined(__linux__) && defined(RENAME_EXCHANGE)
    return ::renameat2(AT_FDCWD, a.c_str(), AT_FDCWD, b.c_str(), RENAME_EXCHANGE) == 0;
#elif defined(__APPLE__) && defined(RENAME_SWAP)
    return ::renamex_np(a.c_str(), b.c_str(), RENAME_SWAP) == 0;
#else
    (void)a;
    (void)b;
    return false;
#endif
  }

  void removeIfUnheld(const std::filesystem::path& temporary) {
    const int fd = ::open(temporary.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
      return;
    }
    if (::flock(fd, LOCK_EX | LOCK_NB) == 0) {
      std::error_code ignored;
      std::filesystem::remove(temporary, ignored);
    }
    ::close(fd);
  }

  std::error_code writeExisting(const std::filesystem::path& path, std::string_view value) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
      return {errno, std::system_category()};
    }
    errno = 0;
    const bool ok = writeAll(fd, value);
    const int error = errno != 0 ? errno : EIO;
    ::close(fd);
    return ok ? std::error_code{} : std::error_code{error, std::system_category()};
  }

} // namespace andromeda::os
