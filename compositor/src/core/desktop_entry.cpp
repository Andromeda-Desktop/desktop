#include "core/desktop_entry.h"

#include "protocols/xdg_dirs.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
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
  } // namespace

  std::string desktopEntryValue(std::string_view appId, std::string_view key) {
    // The id comes from the client: only a plain file name may reach the path.
    if (appId.empty() || appId.contains('/') || appId.starts_with('.')) {
      return {};
    }
    std::vector<fs::path> dirs = {fs::path(xdg::dataHome()) / "applications"};
    for (const std::string& dir : xdg::dataDirs()) {
      dirs.push_back(fs::path(dir) / "applications");
    }
    const std::string wanted = lower(appId);
    for (const std::string& name : {std::string(appId), wanted}) {
      for (const fs::path& dir : dirs) {
        if (std::string value = groupValue(dir / (name + ".desktop"), key); !value.empty()) {
          return value;
        }
      }
    }
    for (const fs::path& dir : dirs) {
      std::error_code ec;
      for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (entry.path().extension() == ".desktop" && lower(groupValue(entry.path(), "StartupWMClass")) == wanted) {
          if (std::string value = groupValue(entry.path(), key); !value.empty()) {
            return value;
          }
        }
      }
    }
    return {};
  }

} // namespace andromeda
