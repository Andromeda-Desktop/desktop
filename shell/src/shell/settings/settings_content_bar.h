#pragma once

#include "shell/settings/settings_bar_management.h"
#include "shell/settings/settings_registry.h"

#include <string>
#include <vector>

class Flex;
class Renderer;

namespace settings {

  class SettingsControlFactory;

  struct SettingsBarContext {
    // The rows of the bar and screen the page shows.
    std::vector<const SettingEntry*> rows;
    SettingsControlFactory* factory = nullptr;
    Renderer* renderer = nullptr;
    std::string wallpaper;
    SettingsBarManagementContext management;
  };

  // The Bar page: its place, when it hides, its shape and size, what stands in it side by side, then the rare ones.
  void addSettingsBar(Flex& content, SettingsBarContext ctx);

} // namespace settings
