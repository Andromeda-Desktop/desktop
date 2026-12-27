#pragma once

#include "shell/settings/settings_registry.h"

#include <functional>
#include <string>
#include <vector>

class Flex;
class Renderer;

namespace settings {

  class SettingsControlFactory;

  // What the custom layout's picture shows: the desktop as it is.
  struct DesktopMix {
    bool bar = true;
    bool islands = true;
    bool bottom = false;
    bool dock = true;
  };

  struct SettingsDesktopLayoutContext {
    // The layout row, and those of the bar, the dock and the windows that show now; each page's writers as they are.
    std::vector<const SettingEntry*> rows;
    SettingsControlFactory* factory = nullptr;
    Renderer* renderer = nullptr;
    std::string wallpaper;
    DesktopMix mix;
    std::size_t barItems = 0;
    std::size_t dockApps = 0;
    // Opens one of the full pages; `highlight` is the key of a row to show there, or empty.
    std::function<void(std::string page, std::string highlight)> open;
  };

  // The Desktop layout page: the four layouts, then the bar, the dock and the windows with their common settings.
  void addSettingsDesktopLayout(Flex& content, const SettingsDesktopLayoutContext& ctx);

} // namespace settings
