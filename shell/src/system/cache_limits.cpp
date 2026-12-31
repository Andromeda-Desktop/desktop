#include "system/cache_limits.h"

#include "core/log.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <linux/openat2.h>
#include <memory>
#include <string_view>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace cache_limits {
  namespace {

    constexpr Logger kLog("cache-limits");
    constexpr std::chrono::hours kInUse{1};
    constexpr std::uint64_t kMiB = 1024 * 1024;

    struct Folder {
      const char* name; // below <cache>/andromeda
      Limit limit;
    };
    // open-once is not here: it holds the files of apps that run now, and the store removes them when they end.
    constexpr std::array kFolders{
        Folder{"fx-programs", {.maxBytes = 16 * kMiB}},          Folder{"gl-programs", {.maxBytes = 16 * kMiB}},
        Folder{"files-icons", {.maxBytes = 32 * kMiB}},          Folder{"peaks", {.maxBytes = 64 * kMiB}},
        Folder{"lock-thumbs", {.maxBytes = 32 * kMiB}},          Folder{"player/art", {.maxBytes = 128 * kMiB}},
        Folder{"player/lyrics", {.maxBytes = 16 * kMiB}},        Folder{"store/opinions", {.maxBytes = 16 * kMiB}},
        Folder{"viewer/sent", {.maxAge = std::chrono::days{7}}}, Folder{"storage", {.maxBytes = 16 * kMiB}},
        Folder{"storage-v3", {.maxBytes = 16 * kMiB}},
    };

    class Fd {
    public:
      explicit Fd(int fd) : m_fd(fd) {}
      Fd(const Fd&) = delete;
      Fd& operator=(const Fd&) = delete;
      ~Fd() {
        if (m_fd >= 0) {
          ::close(m_fd);
        }
      }
      [[nodiscard]] int get() const noexcept { return m_fd; }

    private:
      int m_fd;
    };

    struct CloseDir {
      void operator()(DIR* dir) const { ::closedir(dir); }
    };

    // A folder below `base`, reached through no symbolic link and no mount; -1 with errno set.
    int openBelow(int base, const std::filesystem::path& folder) {
      open_how how{};
      how.flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC;
      how.resolve = RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS | RESOLVE_NO_XDEV;
      return static_cast<int>(::syscall(SYS_openat2, base, folder.c_str(), &how, sizeof(how)));
    }

    // A file that went away meanwhile, or a link or a mount in the place of a folder, is nothing to report.
    void report(std::string_view action, const std::filesystem::path& path) {
      const int error = errno;
      if (error != ENOENT && error != ENOTDIR && error != ELOOP && error != EXDEV) {
        kLog.warn("cannot {} {}: {}", action, path.string(), std::generic_category().message(error));
      }
    }

    void scan(
        int root, const std::filesystem::path& relative, std::vector<Entry>& files,
        std::vector<std::filesystem::path>& folders
    ) {
      const int fd = openBelow(root, relative);
      if (fd < 0) {
        report("open", relative);
        return;
      }
      const std::unique_ptr<DIR, CloseDir> dir(::fdopendir(fd));
      if (dir == nullptr) {
        report("list", relative);
        ::close(fd);
        return;
      }
      struct stat self{};
      if (::fstat(fd, &self) != 0) {
        report("read", relative);
        return;
      }
      for (;;) {
        errno = 0;
        const dirent* item = ::readdir(dir.get());
        if (item == nullptr) {
          break;
        }
        const std::string_view name = item->d_name;
        if (name == "." || name == "..") {
          continue;
        }
        struct stat st{};
        if (::fstatat(fd, item->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
          report("read", relative / name);
        } else if (S_ISDIR(st.st_mode)) {
          folders.push_back(relative / name);
        } else if (S_ISREG(st.st_mode) && st.st_dev == self.st_dev) {
          files.push_back(
              {.path = relative / name,
               .bytes = static_cast<std::uint64_t>(st.st_size),
               .lastUse = std::chrono::sys_seconds{std::chrono::seconds{std::max(st.st_atime, st.st_mtime)}}}
          );
        }
      }
      if (errno != 0) {
        report("list", relative);
      }
    }

  } // namespace

  std::vector<std::filesystem::path>
  plan(std::vector<Entry> entries, const Limit& limit, std::chrono::sys_seconds now) {
    std::ranges::sort(entries, {}, &Entry::lastUse);
    std::uint64_t total = 0;
    for (const Entry& entry : entries) {
      total += entry.bytes;
    }
    std::vector<std::filesystem::path> doomed;
    for (Entry& entry : entries) {
      const auto unused = now - entry.lastUse;
      if (unused < kInUse) {
        break;
      }
      if ((limit.maxAge.has_value() && unused > *limit.maxAge) || total > limit.maxBytes) {
        total -= entry.bytes;
        doomed.push_back(std::move(entry.path));
      }
    }
    return doomed;
  }

  void trim(
      const std::filesystem::path& base, const std::filesystem::path& folder, const Limit& limit,
      std::chrono::sys_seconds now
  ) {
    const Fd top(::open(base.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (top.get() < 0) {
      report("open", base);
      return;
    }
    const Fd root(openBelow(top.get(), folder));
    if (root.get() < 0) {
      report("open", base / folder);
      return;
    }
    std::vector<Entry> files;
    std::vector<std::filesystem::path> folders{"."};
    while (!folders.empty()) {
      const std::filesystem::path relative = std::move(folders.back());
      folders.pop_back();
      scan(root.get(), relative, files, folders);
    }
    for (const std::filesystem::path& path : plan(std::move(files), limit, now)) {
      const Fd parent(openBelow(root.get(), path.parent_path()));
      if (parent.get() < 0 || ::unlinkat(parent.get(), path.filename().c_str(), 0) != 0) {
        report("delete", base / folder / path);
      }
    }
  }

  void trimAll(const std::filesystem::path& cacheHome, std::chrono::sys_seconds now) {
    for (const Folder& folder : kFolders) {
      trim(cacheHome, std::filesystem::path("andromeda") / folder.name, folder.limit, now);
    }
  }

} // namespace cache_limits
