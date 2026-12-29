#include "core/desktop_entry.h"

#include "protocols/xdg_dirs.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace andromeda {

  namespace {
    namespace fs = std::filesystem;

    std::string lower(std::string_view text) {
      std::string out(text);
      std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      return out;
    }

    // The value of `key` in the entry's first group, or empty.
    std::string groupValue(const fs::path& file, std::string_view key) {
      std::ifstream in(file);
      bool inGroup = false;
      for (std::string line; std::getline(in, line);) {
        if (line.starts_with('[')) {
          if (inGroup) {
            break;
          }
          inGroup = true;
        } else if (inGroup && line.size() > key.size() && line.starts_with(key) && line[key.size()] == '=') {
          return line.substr(key.size() + 1);
        }
      }
      return {};
    }

    // Cached until a directory changes.
    std::vector<fs::path> entriesOfClass(const std::vector<fs::path>& dirs, const std::string& wmClass) {
      static std::mutex mutex;
      static std::vector<std::pair<fs::path, fs::file_time_type>> indexed;
      static std::unordered_map<std::string, std::vector<fs::path>> classes;
      std::vector<std::pair<fs::path, fs::file_time_type>> now;
      for (const fs::path& dir : dirs) {
        std::error_code ec;
        // Nix keeps every time fixed: a new profile shows only as another directory behind the same path.
        const fs::path target = fs::canonical(dir, ec);
        now.emplace_back(target, fs::last_write_time(dir, ec));
      }
      const std::scoped_lock lock(mutex);
      if (now != indexed) {
        classes.clear();
        for (const fs::path& dir : dirs) {
          std::error_code ec;
          for (const auto& entry : fs::directory_iterator(dir, ec)) {
            if (entry.path().extension() != ".desktop") {
              continue;
            }
            if (const std::string name = groupValue(entry.path(), "StartupWMClass"); !name.empty()) {
              classes[lower(name)].push_back(entry.path());
            }
          }
        }
        indexed = std::move(now);
      }
      const auto found = classes.find(wmClass);
      return found != classes.end() ? found->second : std::vector<fs::path>{};
    }

    std::vector<fs::path> applicationDirs() {
      std::vector<fs::path> dirs = {fs::path(xdg::dataHome()) / "applications"};
      for (const std::string& dir : xdg::dataDirs()) {
        dirs.push_back(fs::path(dir) / "applications");
      }
      return dirs;
    }

    // The id comes from the client: only a plain file name may reach the path.
    bool plainFileName(std::string_view appId) {
      return !appId.empty() && !appId.contains('/') && !appId.starts_with('.');
    }
  } // namespace

  std::string namedDesktopEntryValue(std::string_view appId, std::string_view key) {
    if (!plainFileName(appId)) {
      return {};
    }
    const std::vector<fs::path> dirs = applicationDirs();
    for (const std::string& name : {std::string(appId), lower(appId)}) {
      for (const fs::path& dir : dirs) {
        if (std::string value = groupValue(dir / (name + ".desktop"), key); !value.empty()) {
          return value;
        }
      }
    }
    return {};
  }

  std::string desktopEntryValue(std::string_view appId, std::string_view key) {
    if (!plainFileName(appId)) {
      return {};
    }
    if (std::string value = namedDesktopEntryValue(appId, key); !value.empty()) {
      return value;
    }
    for (const fs::path& file : entriesOfClass(applicationDirs(), lower(appId))) {
      if (std::string value = groupValue(file, key); !value.empty()) {
        return value;
      }
    }
    return {};
  }

} // namespace andromeda
