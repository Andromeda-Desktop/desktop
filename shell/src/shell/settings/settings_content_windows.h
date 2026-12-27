#pragma once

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
  };

  // The Windows page: how windows stand and what the overview shows as pictures, then their title bars, the focus, the
  // window switcher and the corners of the screen.
  void addSettingsWindows(Flex& content, SettingsWindowsContext ctx);

} // namespace settings
