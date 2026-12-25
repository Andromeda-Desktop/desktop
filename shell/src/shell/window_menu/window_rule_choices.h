#pragma once

#include "system/window_rule_settings.h"

#include <cstdint>
#include <string>

// "Always for <app>" in a window's menu: each row makes what the window is now the way the app's next windows open.
namespace shell::window_menu {

  enum class Always : std::uint8_t { Workspace, Size, Place, Float, OnTop };

  // The window as it is.
  struct WindowNow {
    std::int32_t workspace = 1;
    std::string workspaceName;
    std::string output; // empty with one display, where naming it would only tie the rule to that display
    std::int32_t width = 0;
    std::int32_t height = 0;
    // From the top-left corner of the space windows have on the display.
    std::int32_t x = 0;
    std::int32_t y = 0;
  };

  // The row is ticked: the app's windows already open the way this one is.
  [[nodiscard]] bool chosen(const WindowRuleSettings& settings, Always row, const WindowNow& now);
  // `settings` after a click on the row: it takes the window as it is, or lets go of what it had taken.
  [[nodiscard]] WindowRuleSettings toggled(WindowRuleSettings settings, Always row, const WindowNow& now);

} // namespace shell::window_menu
