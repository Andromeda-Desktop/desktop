#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

class ConfigService;
struct Config;
enum class ThemeMode : std::uint8_t;

// The lock screen's own wallpaper as the pickers choose it, for every display at once.
namespace lock_wallpaper {

  // The folder its pictures come from: its own, else the desktop's.
  [[nodiscard]] std::string directory(const Config& config, ThemeMode mode);
  // What lockscreen.wallpaper_directory holds for this folder: empty for the desktop's own, so it follows that one.
  [[nodiscard]] std::string directorySetting(const Config& config, ThemeMode mode, const std::filesystem::path& folder);
  // A file, "color:#rrggbb", or "" for the desktop's wallpaper. What a single display had of its own ends.
  bool apply(ConfigService& config, const std::string& value);

} // namespace lock_wallpaper
