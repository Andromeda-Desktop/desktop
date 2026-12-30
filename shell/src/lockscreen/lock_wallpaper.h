#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace lock_wallpaper {

  // wallpaper_outputs value that shows the desktop wallpaper on that display, whatever lockscreen.wallpaper says.
  inline constexpr const char* kDesktop = "desktop";

  inline constexpr std::array<std::string_view, 5> kVideoExtensions{".mp4", ".webm", ".mkv", ".mov", ".m4v"};
  inline constexpr std::array<std::string_view, 2> kShaderExtensions{".frag", ".glsl"};

  // The files liveType() knows, as a file dialog's filter.
  [[nodiscard]] inline std::vector<std::string> liveExtensions() {
    std::vector<std::string> all(kVideoExtensions.begin(), kVideoExtensions.end());
    all.insert(all.end(), kShaderExtensions.begin(), kShaderExtensions.end());
    return all;
  }

  // "video" or "shader" for a wallpaper the lock helper plays (by file extension), else empty.
  [[nodiscard]] inline std::string liveType(const std::string& path) {
    std::string extension = std::filesystem::path(path).extension().string();
    std::ranges::transform(extension, extension.begin(), [](unsigned char c) { return std::tolower(c); });
    if (std::ranges::contains(kVideoExtensions, extension)) {
      return "video";
    }
    if (std::ranges::contains(kShaderExtensions, extension)) {
      return "shader";
    }
    return {};
  }

} // namespace lock_wallpaper
