#pragma once

#include <string>
#include <vector>

class Flex;

namespace settings {

  class SettingsControlFactory;
  struct SettingEntry;

  struct SettingsNotificationsContext {
    std::vector<const SettingEntry*> rows; // the page's, those that show now, a focus's own ones with them
    SettingsControlFactory* factory = nullptr;
    std::string detail; // "focus:<name>" and its id after a tab while a focus is open, else empty
  };

  // The Notifications page: what is kept, each focus with what breaks through it, and the apps with a rule of their
  // own; or one focus.
  void addSettingsNotifications(Flex& content, SettingsNotificationsContext ctx);

} // namespace settings
