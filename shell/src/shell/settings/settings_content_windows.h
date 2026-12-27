#pragma once

#include <functional>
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
    // The part standing open; the window clears it on leaving.
    std::string* open = nullptr;
    // A search result's row, which may stand in a closed part.
    std::string highlight;
    std::function<void()> rebuild;
  };

  // The Windows page: how windows stand as pictures, the room between them and their title bars, then a row for each
  // further part: snapping and focus, the overview, the window switcher and the corners of the screen.
  void addSettingsWindows(Flex& content, SettingsWindowsContext ctx);

} // namespace settings
