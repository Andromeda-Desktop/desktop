#pragma once

#include "shell/settings/settings_content.h"
#include "shell/wallpaper/wallpaper_selection.h"

#include <functional>
#include <string>
#include <vector>

class Renderer;
class ThumbnailService;
class WallpaperScanner;
class WaylandConnection;

namespace settings {

  class SettingsControlFactory;

  struct WallpaperPickerContext {
    const WaylandConnection* wayland = nullptr;
    ThumbnailService* thumbnails = nullptr;
    WallpaperScanner& scanner;
    // The display the picker sets, as in the wallpaper panel; empty is All Displays.
    std::string& display;
    // The part of the day whose picture the grid sets, a key of [wallpaper.automation], while the wallpaper follows it.
    std::string& dayPart;
    // The picks made while the window is open, for the undo arrow.
    std::vector<wallpaper::ReplacedSelection>& replaced;
    bool lightMode = false;
    std::function<void()> requestFrame;
    std::function<void()> openPanel;
    // The page's rows, those that show now, and what draws them.
    std::vector<const SettingEntry*> rows;
    // The button that opens the widgets' editor; null without one.
    const SettingEntry* editWidgets = nullptr;
    SettingsControlFactory* factory = nullptr;
    Renderer* renderer = nullptr;
    std::string wallpaper;
  };

  // The Wallpaper page: the pictures, how one fills the screen and changes, the icons on the desktop, then the rare
  // ones.
  void addSettingsWallpaper(Flex& content, const SettingsContentContext& ctx, WallpaperPickerContext picker);

} // namespace settings
