#pragma once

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
  };

  // The Launcher page over its lists: how it looks as pictures, what search finds as small buttons.
  void addSettingsLauncher(Flex& content, SettingsLauncherContext ctx);

} // namespace settings
