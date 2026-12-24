#include "launcher/typed_path.h"

#include "util/string_utils.h"

#include <glib.h>

#include <algorithm>
#include <cstdlib>
#include <system_error>
#include <tuple>
#include <utility>

namespace launcher {

  namespace fs = std::filesystem;

  namespace {
    // Without case and accents, as the index folds names: "resume" finds "Résumé".
    std::string fold(const std::string& name) {
      const std::string lower = StringUtils::foldForSearch(name);
      gchar* split = g_utf8_normalize(lower.c_str(), static_cast<gssize>(lower.size()), G_NORMALIZE_NFD);
      if (split == nullptr) {
        return lower; // not UTF-8
      }
      std::string out;
      for (const char* at = split; *at != '\0'; at = g_utf8_next_char(at)) {
        if (g_unichar_type(g_utf8_get_char(at)) != G_UNICODE_NON_SPACING_MARK) {
          out.append(at, g_utf8_next_char(at));
        }
      }
      g_free(split);
      return out;
    }
  } // namespace

  std::optional<TypedPath> typedPath(std::string_view text) {
    text = StringUtils::trimLeftView(text);
    std::string path;
    if (text == "~" || text.starts_with("~/")) {
      const char* home = std::getenv("HOME");
      if (home == nullptr || home[0] != '/') {
        return std::nullopt;
      }
      path = std::string(home) + (text == "~" ? std::string("/") : std::string(text.substr(1)));
    } else if (text.starts_with('/')) {
      const std::size_t second = text.find('/', 1);
      std::error_code ec;
      if (second == std::string_view::npos || !fs::is_directory(fs::path(text.substr(0, second + 1)), ec)) {
        return std::nullopt;
      }
      path = std::string(text);
    } else {
      return std::nullopt;
    }
    const std::size_t slash = path.rfind('/');
    std::string last = path.substr(slash + 1);
    if (last == ".." || last == ".") {
      last.clear(); // the folder it names
    } else {
      path.resize(slash + 1);
    }
    fs::path folder = fs::path(path + "/").lexically_normal();
    if (folder.has_parent_path() && !folder.has_filename() && folder != folder.root_path()) {
      folder = folder.parent_path(); // no slash at the end
    }
    return TypedPath{.folder = std::move(folder), .last = std::move(last)};
  }

  std::vector<FolderEntry> folderEntries(const TypedPath& typed, std::size_t limit) {
    constexpr std::size_t kMaxRead = 20'000;
    const std::string needle = fold(typed.last);
    struct Match {
      int rank = 0; // 0 typed in full, 1 starts with it, 2 has it
      bool file = true;
      std::string name; // folded
      fs::path path;
    };
    std::vector<Match> matches;
    std::error_code ec;
    std::size_t read = 0;
    for (fs::directory_iterator it(typed.folder, ec), end; !ec && it != end && read < kMaxRead; it.increment(ec), ++read) {
      const std::string name = it->path().filename().string();
      if (name.starts_with('.') && !typed.last.starts_with('.')) {
        continue;
      }
      std::string folded = fold(name);
      const std::size_t at = folded.find(needle);
      if (at == std::string::npos) {
        continue;
      }
      std::error_code kind;
      const bool folder = it->is_directory(kind);
      matches.push_back({.rank = folded == needle ? 0 : at == 0 ? 1 : 2, .file = !folder, .name = std::move(folded),
                         .path = it->path()});
    }
    std::ranges::sort(matches, {}, [](const Match& m) { return std::tie(m.rank, m.file, m.name, m.path); });

    std::vector<FolderEntry> out;
    std::error_code own;
    if (typed.last.empty() && fs::is_directory(typed.folder, own)) {
      out.push_back({.path = typed.folder, .folder = true, .repo = false});
    }
    for (Match& match : matches) {
      if (out.size() >= limit) {
        break;
      }
      out.push_back({.path = std::move(match.path), .folder = !match.file, .repo = false});
    }
    for (FolderEntry& entry : out) {
      std::error_code git;
      entry.repo = entry.folder && fs::exists(entry.path / ".git", git);
    }
    return out;
  }

} // namespace launcher
