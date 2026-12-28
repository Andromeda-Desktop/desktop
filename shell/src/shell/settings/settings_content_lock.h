#pragma once

#include "config/config_types.h"
#include "lockscreen/lockscreen_settings.h"
#include "shell/settings/settings_registry.h"

#include <string>
#include <vector>

class Flex;
class Renderer;

namespace settings {

  class SettingsControlFactory;

  struct SettingsLockContext {
    std::vector<const SettingEntry*> rows;
    // The buttons that have no path of their own: null without them.
    const SettingEntry* edit = nullptr;
    const SettingEntry* manageFaces = nullptr;
    SettingsControlFactory* factory = nullptr;
    Renderer* renderer = nullptr;
    // The desktop's; the lock screen's own wins.
    std::string wallpaper;
    LockscreenConfig lock;
  };

  // The Lock screen page: how it looks, what stands behind it, when it locks, the ways in, then what is on it.
  void addSettingsLock(Flex& content, const SettingsLockContext& ctx);

} // namespace settings
