#pragma once

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <string>

namespace lock_wallpaper {

  // wallpaper_outputs value that shows the desktop wallpaper on that display, whatever lockscreen.wallpaper says.
  inline constexpr const char* kDesktop = "desktop";

  // "video" or "shader" for a wallpaper the lock helper plays (by file extension), else empty.
  [[nodiscard]] inline std::string liveType(const std::string& path) {
    std::string extension = std::filesystem::path(path).extension().string();
    std::ranges::transform(extension, extension.begin(), [](unsigned char c) { return std::tolower(c); });
    if (extension == ".mp4" || extension == ".webm" || extension == ".mkv" || extension == ".mov" || extension == ".m4v") {
      return "video";
    }
    if (extension == ".frag" || extension == ".glsl") {
      return "shader";
    }
    return {};
  }

} // namespace lock_wallpaper
