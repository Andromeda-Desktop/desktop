#pragma once

#include "shell/settings/settings_row_pieces.h"

#include <functional>
#include <string>
#include <vector>

class Flex;

namespace settings {

  class SettingsControlFactory;
  struct SettingEntry;

  struct SettingsAccessibilityContext {
    // The part's rows, those that show now.
    std::vector<const SettingEntry*> rows;
    // The size of all text, which Appearance shows too; may be null.
    const SettingEntry* textSize = nullptr;
    SettingsControlFactory* factory = nullptr;
    std::string pointerSize; // px, empty without a compositor that says it
    std::function<void(const std::string& px)> setPointerSize;
    OpenPart parts;
    std::string* door = nullptr; // the need the page shows: see, hear, type, point or speak
  };

  // The Accessibility page: a door for each need, and the open one's cards under them. A row that the page does not
  // know, from a newer section, still shows.
  void addSettingsAccessibility(Flex& content, const SettingsAccessibilityContext& ctx);

} // namespace settings
