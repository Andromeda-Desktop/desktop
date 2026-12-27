#pragma once

#include "shell/settings/settings_registry.h"
#include "shell/settings/settings_row_pieces.h"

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
    OpenPart parts;
    std::function<void()> openDesktop;
  };

  // The Appearance page: the look as pictures and the main color, the text, then glass, corners and motion; "More" by a
  // group holds the rare ones.
  void addSettingsAppearance(Flex& content, const SettingsAppearanceContext& ctx);

} // namespace settings
