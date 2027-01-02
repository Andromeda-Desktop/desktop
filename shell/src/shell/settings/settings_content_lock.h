#pragma once

#include "config/config_types.h"
#include "lockscreen/lockscreen_settings.h"
#include "shell/settings/settings_registry.h"
#include "shell/settings/settings_row_pieces.h"

#include <string>
#include <vector>

class AnimationManager;
class Flex;
class Renderer;

namespace settings {

  class SettingsControlFactory;

  struct SettingsLockContext {
    std::vector<const SettingEntry*> rows;
    // The editor's button, which has no path of its own: null without it.
    const SettingEntry* edit = nullptr;
    std::function<void()> openUnlock;
    // When the session locks by itself, and the Battery page's times behind it.
    std::string locks;
    std::function<void()> openTimes;
    // The Wallpaper app with the lock screen to pick for.
    std::function<void()> openWallpaper;
    SettingsControlFactory* factory = nullptr;
    Renderer* renderer = nullptr;
    // The desktop's; the lock screen's own wins.
    std::string wallpaper;
    LockscreenConfig lock;
    OpenPart parts;
    // For the preview, which is built by the lock screen's own code.
    AnimationManager* animations = nullptr;
    bool h24 = true;
    // The lock screen's own picture is a video that cannot play here.
    bool videoBroken = false;
  };

  // The Lock screen page: how it looks, when it locks, what notifications say, then a row for the ways in, the
  // greeting and what stands behind it.
  void addSettingsLock(Flex& content, const SettingsLockContext& ctx);

} // namespace settings
