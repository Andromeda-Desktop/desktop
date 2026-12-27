#pragma once

#include "config/config_types.h"
#include "shell/settings/settings_registry.h"
#include "shell/settings/settings_row_pieces.h"

#include <string>
#include <vector>

class Flex;
class Renderer;

namespace settings {

  class SettingsControlFactory;

  struct SettingsLockContext {
    std::vector<const SettingEntry*> rows;
    // The editor's button, which has no path of its own: null without it.
    const SettingEntry* edit = nullptr;
    std::function<void()> openUnlock;
    SettingsControlFactory* factory = nullptr;
    Renderer* renderer = nullptr;
    // The desktop's; the lock screen's own wins.
    std::string wallpaper;
    LockscreenConfig lock;
    OpenPart parts;
  };

  // The Lock screen page: how it looks, when it locks, what notifications say, then a row for the ways in, the
  // greeting and what stands behind it.
  void addSettingsLock(Flex& content, const SettingsLockContext& ctx);

} // namespace settings
