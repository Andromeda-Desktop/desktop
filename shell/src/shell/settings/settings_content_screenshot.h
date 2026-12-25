#pragma once

#include <vector>

class Flex;

namespace settings {

  class SettingsControlFactory;
  struct SettingEntry;

  // Screenshots on the Apps and tools page: where they go, what happens next, and how they are taken. `rows` are the
  // part's, those that show now.
  void addSettingsScreenshot(Flex& content, std::vector<const SettingEntry*> rows, SettingsControlFactory& factory);

} // namespace settings
