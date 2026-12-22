#pragma once

#include "shell/settings/settings_content.h"

#include <functional>
#include <string>

class ThumbnailService;
class WallpaperScanner;
class WaylandConnection;

namespace settings {

  struct WallpaperPickerContext {
    const WaylandConnection* wayland = nullptr;
    ThumbnailService* thumbnails = nullptr;
    WallpaperScanner& scanner;
    // The display the picker sets, as in the wallpaper panel; empty is All Displays.
    std::string& display;
    bool lightMode = false;
    std::function<void()> requestFrame;
    std::function<void()> openPanel;
  };

  // The picture picker that leads the Wallpaper page.
  void addSettingsWallpaper(Flex& content, const SettingsContentContext& ctx, WallpaperPickerContext picker);

} // namespace settings
