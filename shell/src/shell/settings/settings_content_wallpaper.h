#pragma once

#include "core/latest_request.h"
#include "shell/settings/settings_content.h"
#include "shell/settings/settings_row_pieces.h"
#include "wallpaper/wallpaper_selection.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

class Renderer;
class ThumbnailService;
class WallpaperScanner;
class WaylandConnection;

namespace settings {

  class SettingsControlFactory;

  // Which of the day's pictures a worker did not find. A picture can be on a mount that does not answer, so the page
  // takes each as there until a worker says otherwise.
  struct DayPictureFiles {
    std::set<std::string> gone;
    std::optional<std::vector<std::filesystem::path>> looking;
    LatestRequest request;
    std::shared_ptr<int> alive = std::make_shared<int>(0);
  };

  struct WallpaperPickerContext {
    const WaylandConnection* wayland = nullptr;
    ThumbnailService* thumbnails = nullptr;
    WallpaperScanner& scanner;
    // The display the picker sets, as in the wallpaper panel; empty is All Displays.
    std::string& display;
    // The part of the day whose picture the grid sets, a key of [wallpaper.automation], while the wallpaper follows it.
    std::string& dayPart;
    DayPictureFiles& dayFiles;
    // The picks made while the window is open, for the undo arrow.
    std::vector<wallpaper::ReplacedSelection>& replaced;
    bool lightMode = false;
    std::function<void()> requestFrame;
    std::function<void()> openPanel;
    // The Wallpaper app with the lock screen to pick for.
    std::function<void()> openLockPicker;
    // The page's rows, those that show now, and what draws them.
    std::vector<const SettingEntry*> rows;
    // The button that opens the widgets' editor; null without one.
    const SettingEntry* editWidgets = nullptr;
    SettingsControlFactory* factory = nullptr;
    Renderer* renderer = nullptr;
    std::string wallpaper;
    OpenPart parts;
  };

  // The lock screen's wallpaper in a few words: the desktop's, or its own name.
  [[nodiscard]] std::string lockWallpaperName(const std::string& own);

  // The Wallpaper page: the picture in use with what is done to it, the pictures to choose from, then the rows that open
  // the lock screen's picture and the desktop's icons and widgets.
  void addSettingsWallpaper(Flex& content, const SettingsContentContext& ctx, WallpaperPickerContext picker);

} // namespace settings
