#pragma once

#include "shell/settings/settings_registry.h"

#include <string>
#include <vector>

class Flex;
class Renderer;

namespace settings {

  class SettingsControlFactory;

  struct SettingsAppearanceContext {
    // The page's rows, those that show now.
    std::vector<const SettingEntry*> rows;
    SettingsControlFactory* factory = nullptr;
    Renderer* renderer = nullptr;
    std::string wallpaper;
  };

  // The Appearance page: light or dark, the main color, the desktop layout and sizes, then glass and shape, then the
  // rare ones.
  void addSettingsAppearance(Flex& content, const SettingsAppearanceContext& ctx);

} // namespace settings
