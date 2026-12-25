#include "folder_queue.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <glib.h>
#include <iterator>
#include <memory>
#include <string_view>
#include <system_error>
#include <utility>

namespace fs = std::filesystem;

namespace {
  std::string collateKey(const std::string& name) {
    const std::unique_ptr<char, decltype(&g_free)> shown(g_filename_display_name(name.c_str()), g_free);
    const std::unique_ptr<char, decltype(&g_free)> key(g_utf8_collate_key_for_filename(shown.get(), -1), g_free);
    return key.get();
  }
} // namespace

bool FolderQueue::hasVideoExtension(const fs::path& path) {
  std::string ext = path.extension().string();
  std::ranges::transform(ext, ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  static constexpr std::array<std::string_view, 16> kExts{".mp4", ".mkv", ".webm", ".mov", ".m4v", ".avi", ".mpg", ".mpeg",
                                                          ".wmv", ".flv", ".ogv", ".3gp", ".ts", ".m2ts", ".mts", ".vob"};
  return std::ranges::contains(kExts, std::string_view(ext));
}

FolderQueue FolderQueue::around(const fs::path& path) {
  if (!path.is_absolute() || !hasVideoExtension(path)) {
    return {};
  }
  using Row = std::pair<std::string, std::string>; // collate key, name
  std::vector<Row> rows;
  const std::string own = path.filename().string();
  std::error_code ec;
  for (fs::directory_iterator it(path.parent_path(), fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
       it.increment(ec)) {
    std::string name = it->path().filename().string();
    if (name == own || name.starts_with('.') || !hasVideoExtension(it->path())) {
      continue;
    }
    // A pipe or a folder with a video's name would hold up or fail the queue.
    if (std::error_code type; it->is_regular_file(type)) {
      std::string key = collateKey(name);
      rows.emplace_back(std::move(key), std::move(name));
    }
  }
  std::ranges::sort(rows);
  const auto here = std::ranges::lower_bound(rows, Row(collateKey(own), own));
  const auto full = [&](const Row& row) { return (path.parent_path() / row.second).string(); };
  const auto first = here - std::min<std::ptrdiff_t>(here - rows.begin(), kMostBefore);
  const auto last = here + std::min<std::ptrdiff_t>(rows.end() - here, kMostAfter);
  FolderQueue queue;
  std::transform(first, here, std::back_inserter(queue.before), full);
  std::transform(here, last, std::back_inserter(queue.after), full);
  return queue;
}
