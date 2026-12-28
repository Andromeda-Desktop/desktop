#pragma once

#include "app_catalog/desktop_entry.h"
#include "system/default_apps.h"

#include <functional>
#include <memory>
#include <span>
#include <string>

class Flex;
class Node;

namespace settings {

  struct SettingsDefaultAppsContext {
    float scale = 1.0F;
    std::span<const DesktopEntry> entries;
    std::function<std::string(default_apps::Category)> currentDefault;
    std::function<void(default_apps::Category, std::string)> setDefault;
    std::function<std::unique_ptr<Node>(const DesktopEntry&, float size)> appIcon; // null for none
  };

  void addSettingsDefaultApps(Flex& content, const SettingsDefaultAppsContext& ctx);

} // namespace settings
