#pragma once

#include "shell/settings/settings_registry.h"
#include "system/window_rule_settings.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

class Flex;
class Node;
class Renderer;
struct DesktopEntry;

namespace settings {

  // "Floats, 380 by 560, stays on top". `screens` gives a display's name for its connector.
  [[nodiscard]] std::string windowRuleSentence(const WindowRuleInfo& rule, std::span<const SelectOption> screens);

  struct SettingsWindowRulesContext {
    float scale = 1.0F;
    std::span<const WindowRuleInfo> rules;
    std::span<const DesktopEntry> entries;
    std::span<const SelectOption> screens;
    std::function<std::unique_ptr<Node>(const DesktopEntry& entry, float size)> appIcon;
    std::function<void(std::string appId)> open;
    std::function<void()> add;
  };

  // "Apps with their own rules": a card for each app, the ones from the user's config files to look at only.
  [[nodiscard]] std::unique_ptr<Flex> makeSettingsWindowRules(const SettingsWindowRulesContext& ctx);

  struct WindowRuleSheetContext {
    float scale = 1.0F;
    WindowRuleSettings settings;
    // The last workspace the menu offers by number, and the named ones.
    std::int32_t workspaces = 5;
    std::vector<std::string> workspaceNames;
    // Empty with one display.
    std::span<const SelectOption> screens;
    // The size of the app's open window.
    std::optional<std::pair<std::int32_t, std::int32_t>> sizeNow;
    Renderer* renderer = nullptr;
    std::string wallpaper;
    std::function<void(WindowRuleSettings settings)> change;
    std::function<void()> remove;
    std::function<void()> done;
  };

  // How one app's windows open: what the sheet over the page holds.
  void addWindowRuleSheet(Flex& body, const WindowRuleSheetContext& ctx);

} // namespace settings
