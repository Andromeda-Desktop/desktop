#include "new_file.h"

#include "protocols/async_file_writer.h"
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

  std::shared_ptr<NewFile> NewFile::at(const std::filesystem::path& target) {
    std::string temp = (target.parent_path() / ("." + target.filename().string() + ".XXXXXX")).string();
    const int fd = mkostemp(temp.data(), O_CLOEXEC);
    if (fd < 0) {
      return nullptr;
    }
    const mode_t mask = umask(0);
    umask(mask);
    (void)fchmod(fd, 0666 & ~mask); // mkostemp makes it for the owner alone
    return std::make_shared<NewFile>(fd, std::move(temp), target);
  }

  void NewFile::finish(std::shared_ptr<NewFile> file, bool written, std::function<void(bool ok)> done) {
    andromeda::runFileOpAsync(
        [file = std::move(file), written] {
          std::error_code ec;
          if (written && fsync(file->fd()) == 0) {
            std::filesystem::rename(file->m_temp, file->m_target, ec);
            if (!ec) {
              return true;
            }
          }
          std::filesystem::remove(file->m_temp, ec);
          return false;
        },
        std::move(done));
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
