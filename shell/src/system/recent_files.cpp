#include "system/recent_files.h"

#include "net/uri.h"

#include <algorithm>
#include <filesystem>
#include <functional>
#include <glib.h>
#include <mutex>
#include <system_error>

namespace {

  std::vector<recent_files::Entry> readRecentPaths(const std::string& file) {
    std::vector<recent_files::Entry> byUse;
    GBookmarkFile* bookmarks = g_bookmark_file_new();
    if (g_bookmark_file_load_from_file(bookmarks, file.c_str(), nullptr)) {
      gsize count = 0;
      gchar** uris = g_bookmark_file_get_uris(bookmarks, &count);
      for (gsize i = 0; i < count; ++i) {
        // GTK moves only the change time when a file is opened again.
        gint64 used = 0;
        for (GDateTime* when : {g_bookmark_file_get_visited_date_time(bookmarks, uris[i], nullptr),
                                g_bookmark_file_get_modified_date_time(bookmarks, uris[i], nullptr)}) {
          used = std::max(used, when != nullptr ? g_date_time_to_unix(when) : 0);
        }
        if (auto path = uri::pathFromFileUri(uris[i])) {
          byUse.emplace_back(used, std::move(*path));
        }
      }
      g_strfreev(uris);
      std::ranges::stable_sort(byUse, std::greater<>{}, &std::pair<gint64, std::string>::first);
    }
    g_bookmark_file_free(bookmarks);
    return byUse;
  }

} // namespace

std::shared_ptr<const std::vector<recent_files::Entry>> recent_files::entries() {
  namespace fs = std::filesystem;
  static std::mutex mutex;
  static fs::path cachedPath;
  static fs::file_time_type modified;
  static std::shared_ptr<const std::vector<Entry>> rows;
  const auto path = fs::path(g_get_user_data_dir()) / "recently-used.xbel";
  const std::lock_guard lock(mutex);
  std::error_code ec;
  const auto current = fs::last_write_time(path, ec);
  if (ec) return std::make_shared<const std::vector<Entry>>();
  if (!rows || current != modified || cachedPath != path) {
    rows = std::make_shared<const std::vector<Entry>>(readRecentPaths(path.string()));
    cachedPath = path;
    modified = current;
  }
  return rows;
}
