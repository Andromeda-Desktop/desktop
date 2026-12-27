#pragma once

#include "shell/settings/settings_row_pieces.h"

#include <string>
#include <vector>

class Flex;
class Renderer;

namespace settings {

  class SettingsControlFactory;
  struct SettingEntry;

  struct SettingsLauncherContext {
    std::vector<const SettingEntry*> rows; // the page's, those that show now
    SettingsControlFactory* factory = nullptr;
    Renderer* renderer = nullptr;
    std::string wallpaper; // empty for none
    OpenPart parts;
  };

  // The Launcher page over its lists: a picture of it at its width, its shape, what search finds, then the clipboard.
  void addSettingsLauncher(Flex& content, SettingsLauncherContext ctx);

} // namespace settings
