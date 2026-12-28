#pragma once

#include "shell/settings/settings_registry.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

class Flex;
class Node;
class Renderer;
struct DesktopEntry;

namespace settings {

  class SettingsControlFactory;

  // Whose dock the page can edit.
  struct DockScreen {
    std::string label;
    std::string table; // of the display's own dock; empty for the one they share
  };
  // Empty with one display and no dock of its own on any: the dock is the same everywhere.
  [[nodiscard]] std::vector<DockScreen> dockScreens(const DockSettings& dock, std::size_t displays);

  // What the page holds open; the window clears it on leaving.
  struct DockPageState {
    bool more = false;
    // The app last taken out of the dock, and the list as it was with it.
    std::string tookOut;
    std::vector<std::string> before;
  };

  struct SettingsDockContext {
    float scale = 1.0F;
    // The dock's rows for the display that is being edited.
    std::vector<const SettingEntry*> rows;
    DockSettings dock;
    // Whether the dock is a pill of the panel now, and where the panel that could hold it stands.
    bool inPanel = false;
    bool panelAtTop = false;
    SettingsControlFactory* factory = nullptr;
    Renderer* renderer = nullptr;
    std::string wallpaper;
    std::function<std::unique_ptr<Node>(const DesktopEntry& entry, float size)> appIcon;
    std::vector<DockScreen> screens;
    std::string screen;
    std::function<void(std::string table)> selectScreen;
    std::function<void()> addScreen;
    // The kept apps as they are now, not as they were when the page was built, and where a new list goes.
    std::function<std::vector<std::string>()> pinned;
    std::vector<std::string> pinnedPath;
    DockPageState* page = nullptr;
    // A search result's row, which may stand behind "More".
    std::string highlight;
    std::function<void()> rebuild;
    std::function<void()> openBar;
  };

  // The Dock page: the dock as it looks, its place, when it hides, its size, what stands in it, then the rare ones.
  void addSettingsDock(Flex& content, const SettingsDockContext& ctx);

} // namespace settings
