#include "lockscreen/lock_wallpaper_selection.h"

#include "config/config_service.h"
#include "config/config_types.h"
#include "lockscreen/lockscreen_settings.h"
#include "wallpaper/wallpaper_paths.h"
#include "wallpaper/wallpaper_settings.h"

#include <system_error>

std::string lock_wallpaper::directory(const Config& config, ThemeMode mode) {
  const std::string& own = lockscreenSettings(config).wallpaperDirectory;
  return own.empty() ? wallpaper::resolveGlobalWallpaperDirectory(wallpaperSettings(config), mode) : own;
}

std::string
lock_wallpaper::directorySetting(const Config& config, ThemeMode mode, const std::filesystem::path& folder) {
  const std::filesystem::path desktop = wallpaper::resolveGlobalWallpaperDirectory(wallpaperSettings(config), mode);
  std::error_code ec;
  return folder == desktop || std::filesystem::equivalent(folder, desktop, ec) ? std::string{} : folder.string();
}

bool lock_wallpaper::apply(ConfigService& config, const std::string& value) {
  const LockscreenConfig& lock = lockscreenSettings(config.config());
  std::vector<std::pair<std::vector<std::string>, ConfigOverrideValue>> changes;
  if (lock.wallpaper != value) {
    changes.push_back({{"lockscreen", "wallpaper"}, value});
  }
  for (const auto& [display, own] : lock.wallpaperOutputs) {
    if (!own.empty()) {
      changes.push_back({{"lockscreen", "wallpaper_outputs", display}, std::string{}});
    }
  }
  return changes.empty() || config.setOverrides(changes);
}
