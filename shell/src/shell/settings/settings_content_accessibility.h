#pragma once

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
  };

  // The Accessibility page: what helps to see, to hear, to type and to point. A row that the page does not know, from a
  // newer section, still shows at the end of its group.
  void addSettingsAccessibility(Flex& content, const SettingsAccessibilityContext& ctx);

} // namespace settings
