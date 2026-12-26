#include "save_file.h"

#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <string>
#include <system_error>
#include <unistd.h>

namespace viewer {

  namespace {
    constexpr int kMostCopies = 10000;

    // A rename itself reaches the disk with its directory.
    void syncFolder(const std::filesystem::path& folder) {
      if (const int dir = ::open(folder.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC); dir >= 0) {
        fsync(dir);
        close(dir);
      }
    }

    void drop(const std::filesystem::path& part) {
      std::error_code ec;
      std::filesystem::remove(part, ec);
    }

    // 0, or the errno; EEXIST when `to` is taken.
    int renameToFree(const std::filesystem::path& from, const std::filesystem::path& to) {
#ifdef RENAME_NOREPLACE
      if (::renameat2(AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), RENAME_NOREPLACE) == 0) {
        return 0;
      }
      if (errno != EINVAL && errno != ENOSYS && errno != EOPNOTSUPP) {
        return errno;
      }
#endif
      // A file system without that flag: a link does not replace a file either.
      if (::link(from.c_str(), to.c_str()) != 0) {
        return errno;
      }
      drop(from);
      return 0;
    }
  } // namespace

  std::optional<FileId> otherVersion(const std::filesystem::path& target, const std::optional<FileId>& known) {
    const auto now = FileId::read(target);
    return now && now != known ? now : std::nullopt;
  }

  Placed placeOver(const std::filesystem::path& part, const std::filesystem::path& target, const std::optional<FileId>& over) {
    // Read before the rename: what is at `target` after it can already be the next program's file.
    const auto file = FileId::read(part);
    if (auto other = otherVersion(target, over)) {
      drop(part);
      return {.path = {}, .file = {}, .other = other};
    }
    std::error_code ec;
    std::filesystem::rename(part, target, ec);
    if (ec) {
      drop(part);
      return {};
    }
    syncFolder(target.parent_path());
    return {.path = target, .file = file, .other = {}};
  }

  Placed placeBeside(const std::filesystem::path& part, const std::filesystem::path& target) {
    const auto file = FileId::read(part);
    for (int i = 1; i < kMostCopies; ++i) {
      const std::string mark = i == 1 ? " (edited)" : " (edited " + std::to_string(i) + ")";
      const auto path = target.parent_path() / (target.stem().string() + mark + target.extension().string());
      const int error = renameToFree(part, path);
      if (error == 0) {
        syncFolder(path.parent_path());
        return {.path = path, .file = file, .other = {}};
      }
      if (error != EEXIST) {
        break;
      }
    }
    drop(part);
    return {};
  }

} // namespace viewer
