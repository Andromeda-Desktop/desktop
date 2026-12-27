#pragma once

#include "shell/settings/settings_row_pieces.h"

#include <functional>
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
    OpenPart parts;
    std::string focusOn; // the id of the Focus that is on, else empty
    std::function<void(const std::string&)> setFocus; // empty id: off; unset without the notification service
    std::function<void(std::string)> openPage;
  };

  // The Notifications page: the Focus to choose, the apps with a rule of their own, then pop-ups and history; or one
  // focus.
  void addSettingsNotifications(Flex& content, SettingsNotificationsContext ctx);

} // namespace settings
