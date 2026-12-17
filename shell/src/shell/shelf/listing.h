#pragma once
#include "shell/shelf/held_files.h"
#include <cstddef>
namespace shelf {
  enum class Tab { Recent, Downloads, Screenshots };
  struct Listing {
    Paths paths;
    std::vector<std::size_t> starts;
    std::vector<std::string> groups;
    bool limited = false;
    // Folder browsing can retain the display name separately from the raw path.
    std::vector<std::string> names;
    std::vector<bool> directories;
    [[nodiscard]] bool isDirectory(std::size_t i) const { return i < directories.size() && directories[i]; }
    [[nodiscard]] std::string name(std::size_t i) const {
      return i < names.size() ? names[i] : paths.at(i).filename().string();
    }
  };
  std::filesystem::path folder(Tab, const std::string& screenshots);
  Listing list(Tab, const std::string& screenshots, const std::string& query, bool expanded = false);
}
