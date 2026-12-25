#pragma once

#include "system/window_rule_settings.h"

#include <cstdint>
#include <string>

// The choices a window's menu and Settings > Windows offer for the way an app's next windows open.
namespace shell::window_menu {

  // "Always for <app>" in the menu: each row makes what the window is now the app's way to open.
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

  // How large the windows open, one of these at a time.
  enum class Size : std::uint8_t { AppDecides, FillsSpace, FullScreen, Own };
  [[nodiscard]] Size sizeOf(const WindowRuleSettings& settings);
  // `width` by `height` is for Own.
  [[nodiscard]] WindowRuleSettings
  withSize(WindowRuleSettings settings, Size size, std::int32_t width = 0, std::int32_t height = 0);

} // namespace shell::window_menu
