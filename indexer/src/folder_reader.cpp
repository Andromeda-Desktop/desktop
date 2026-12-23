#include "folder_reader.h"

#include "skip_rules.h"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <string_view>
#include <utility>

namespace andromeda::index {

  namespace {
    std::int64_t nanos(const struct timespec& t) { return t.tv_sec * 1'000'000'000LL + t.tv_nsec; }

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
    std::vector<std::string> names;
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
        names.emplace_back(name);
      }
    }
    for (std::string& name : names) {
      struct stat st {};
      if (fstatat(fd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) {
        continue;
      }
      const bool isDir = S_ISDIR(st.st_mode);
      // Go's module store, <GOPATH>/pkg/mod, has no marker of its own; a project's own pkg/mod holds no cache/download.
      if (isDir && name == "mod" && path.ends_with("/pkg") && faccessat(fd, "mod/cache/download", F_OK, 0) == 0) {
        continue;
      }
      // Another filesystem below the root is a mount (phone, network share, removable drive): never crossed.
      if ((!isDir && !S_ISREG(st.st_mode)) || (isDir && (skipFolderName(name) || st.st_dev != device || temporaryFolder(st)))) {
        continue;
      }
      out.push_back({std::move(name), nanos(st.st_mtim), isDir ? 0 : static_cast<std::int64_t>(st.st_size), isDir});
    }
    closedir(stream);
    return repo ? FolderRead::Repo : FolderRead::Ok;
  }

  std::int64_t mtimeOf(const std::string& path) {
    struct stat st {};
    return stat(path.c_str(), &st) == 0 ? nanos(st.st_mtim) : -1;
  }

} // namespace andromeda::index
