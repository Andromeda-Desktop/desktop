#pragma once

#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>

namespace andromeda {

  // The format of the window list crash restore reads: session.json, and session-crash.json copied from it.
  inline constexpr int kWindowListVersion = 1;

  [[nodiscard]] inline bool isWindowList(const nlohmann::json& list) {
    const auto version = list.is_object() ? list.find("version") : list.end();
    return version != list.end() && *version == kWindowListVersion;
  }

  // The windows of the list in `file`; none from a file of another version, which stays as it is.
  [[nodiscard]] inline nlohmann::json readWindowList(const std::filesystem::path& file) {
    std::ifstream in(file);
    const nlohmann::json list = nlohmann::json::parse(in, nullptr, false);
    if (isWindowList(list)) {
      if (const auto windows = list.find("windows"); windows != list.end() && windows->is_array()) {
        return *windows;
      }
    }
    return nlohmann::json::array();
  }

} // namespace andromeda
