#include "new_file.h"

#include "protocols/async_file_writer.h"
#include "protocols/os.h"
#include "protocols/uri.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <format>
#include <gio/gio.h>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>

namespace viewer {

  std::shared_ptr<NewFile> NewFile::at(const std::filesystem::path& wanted) {
    const auto target = andromeda::resolveWriteTarget(wanted); // a link stays a link
    if (!target) {
      return nullptr;
    }
    std::string temp = (target->parent_path() / ("." + target->filename().string() + ".XXXXXX")).string();
    const int fd = mkostemp(temp.data(), O_CLOEXEC);
    if (fd < 0) {
      return nullptr;
    }
    const mode_t mask = umask(0);
    umask(mask);
    struct stat old {};
    const bool replaces = ::stat(target->c_str(), &old) == 0;
    const mode_t mode = replaces ? old.st_mode & 07777 : 0666 & ~mask; // mkostemp makes it for the owner alone
    // As writeFileReplacing: the person's own file hands on its group, before the mode lets that group in, and these
    // three errors say that the file system keeps no modes.
    struct stat made {};
    const bool grouped = !replaces || old.st_uid != ::geteuid()
        || (::fstat(fd, &made) == 0
            && (made.st_gid == old.st_gid || ::fchown(fd, static_cast<uid_t>(-1), old.st_gid) == 0));
    if (!grouped || (::fchmod(fd, mode) != 0 && replaces && errno != EPERM && errno != ENOTSUP && errno != ENOSYS)) {
      ::close(fd);
      ::unlink(temp.c_str());
      return nullptr;
    }
    return std::make_shared<NewFile>(fd, std::move(temp), *target);
  }

  void NewFile::finish(std::shared_ptr<NewFile> file, bool written, std::function<void(bool ok)> done) {
    andromeda::runFileOpAsync(
        [file = std::move(file), written] {
          std::error_code ec;
          if (written && keepAttributes(file->m_target, file->fd()) && fsync(file->fd()) == 0) {
            std::filesystem::rename(file->m_temp, file->m_target, ec);
            if (!ec) {
              return andromeda::syncPublishedPath(file->m_target.parent_path());
            }
          }
          std::filesystem::remove(file->m_temp, ec);
          return false;
        },
        std::move(done));
  }

  bool keepAttributes(const std::filesystem::path& target, int fd) {
    struct stat old {};
    if (::lstat(target.c_str(), &old) != 0) {
      return errno == ENOENT;
    }
    // As writeFileReplacing: only the person's own file hands on.
    if (!S_ISREG(old.st_mode) || old.st_uid != ::geteuid()) {
      return true;
    }
    const int source = ::open(target.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (source < 0) {
      return errno == ENOENT;
    }
    struct stat made {};
    bool kept = ::fstat(fd, &made) == 0;
    // Setting a user.* attribute needs a writable file.
    const bool locked = kept && (made.st_mode & S_IWUSR) == 0;
    kept = kept && (!locked || ::fchmod(fd, (made.st_mode & 07777) | S_IWUSR) == 0);
    kept = kept && andromeda::os::copyAttributes(source, fd, true);
    kept = kept && (!locked || ::fchmod(fd, made.st_mode & 07777) == 0);
    ::close(source);
    return kept;
  }

  // A name nothing has yet: "Trail guide", "Trail guide 2".
  std::filesystem::path freeName(const std::filesystem::path& wanted) {
    std::error_code ec;
    std::filesystem::path path = wanted;
    for (int i = 2; std::filesystem::exists(path, ec); ++i) {
      path = wanted.parent_path() / std::format("{} {}{}", wanted.stem().string(), i, wanted.extension().string());
    }
    return path;
  }

  std::filesystem::path placeToSend(const std::string& name) {
    std::error_code ec;
    const std::filesystem::path folder = std::filesystem::path(g_get_user_cache_dir()) / "andromeda" / "viewer" / "sent";
    std::filesystem::create_directories(folder, ec);
    std::filesystem::permissions(folder, std::filesystem::perms::owner_all, ec);
    for (const auto& old : std::filesystem::directory_iterator(folder, ec)) {
      if (std::filesystem::file_time_type::clock::now() - old.last_write_time(ec) > std::chrono::hours(24)) {
        std::filesystem::remove_all(old.path(), ec);
      }
    }
    return freeName(folder / name);
  }

  std::filesystem::path writableFolder(const std::filesystem::path& folder) {
    if (access(folder.c_str(), W_OK | X_OK) == 0) {
      return folder;
    }
    const char* documents = g_get_user_special_dir(G_USER_DIRECTORY_DOCUMENTS);
    return documents != nullptr ? documents : g_get_home_dir();
  }

  std::vector<std::filesystem::path> filesIn(const std::filesystem::path& folder, const std::function<bool(const std::filesystem::path&)>& keep) {
    std::vector<std::filesystem::path> out;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(folder, ec)) {
      if (entry.is_regular_file(ec) && !entry.path().filename().string().starts_with('.') && keep(entry.path())) {
        out.push_back(entry.path());
      }
    }
    std::ranges::sort(out, [](const auto& a, const auto& b) { return StringUtils::naturalCaseInsensitiveLess(a.filename().string(), b.filename().string()); });
    return out;
  }

  // Opens the folder of a file with the file picked out.
  void showInFiles(const std::filesystem::path& path) {
    andromeda::runFileOpAsync([path] {
      GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
      if (bus != nullptr) {
        const std::string file = uri::fileUri(path.string());
        const char* uris[] = {file.c_str(), nullptr};
        GVariant* reply = g_dbus_connection_call_sync(bus, "org.freedesktop.FileManager1", "/org/freedesktop/FileManager1",
                                                      "org.freedesktop.FileManager1", "ShowItems", g_variant_new("(^ass)", uris, ""),
                                                      nullptr, G_DBUS_CALL_FLAGS_NONE, 10000, nullptr, nullptr);
        if (reply != nullptr) {
          g_variant_unref(reply);
        }
      }
      g_clear_object(&bus);
      return true;
    });
  }

} // namespace viewer
