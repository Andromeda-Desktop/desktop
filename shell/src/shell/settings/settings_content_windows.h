#pragma once

#include "shell/settings/settings_row_pieces.h"

#include <string>
#include <vector>

class Flex;
class Renderer;

namespace settings {

  class SettingsControlFactory;
  struct SettingEntry;

  struct SettingsWindowsContext {
    std::vector<const SettingEntry*> rows; // the page's, those that show now
    SettingsControlFactory* factory = nullptr;
    Renderer* renderer = nullptr;
    std::string wallpaper; // empty for none
    OpenPart parts;
  };

  // The Windows page: how windows stand, the overviews and the title bar buttons as pictures, each with its settings, then
  // a row for each further part: snapping and focus, the window switcher and the corners of the screen.
  void addSettingsWindows(Flex& content, SettingsWindowsContext ctx);

} // namespace settings
