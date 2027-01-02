#pragma once

#include "shell/settings/settings_bar_management.h"
#include "shell/settings/settings_bar_items.h"
#include "shell/settings/settings_registry.h"

#include <functional>
#include <optional>
#include <string>
#include <vector>

class Flex;
class Renderer;

namespace settings {

  class SettingsControlFactory;

  struct SettingsBarContext {
    // The rows of the bar and screen the page shows.
    std::vector<const SettingEntry*> rows;
    SettingsControlFactory* factory = nullptr;
    SettingsBarManagementContext management;
    // Whether the rare rows show; the window clears it on leaving.
    bool* more = nullptr;
    std::function<void()> rebuild;
    Renderer* renderer = nullptr;
    std::optional<BarRemoval>* removed = nullptr; // the window clears it on leaving
  };

  // The System bar page: what stands in it, then its place, hiding, shape and size; the rare rows behind "More".
  void addSettingsBar(Flex& content, SettingsBarContext ctx);

} // namespace settings
