#include "shell/window_menu/window_rule_choices.h"

namespace shell::window_menu {

  bool chosen(const WindowRuleSettings& settings, Always row, const WindowNow& now) {
    switch (row) {
    case Always::Workspace:
      return (now.workspaceName.empty() ? settings.workspaceName.empty() && settings.workspace == now.workspace
                                        : settings.workspaceName == now.workspaceName)
          && (now.output.empty() || settings.output == now.output);
    case Always::Size:
      return settings.width == now.width && settings.height == now.height;
    case Always::Place:
      return settings.position == WindowRuleSettings::Position{.x = now.x, .y = now.y};
    case Always::Float:
      return settings.floating == true;
    case Always::OnTop:
      return settings.pinned == true;
    }
    return false;
  }

  WindowRuleSettings toggled(WindowRuleSettings settings, Always row, const WindowNow& now) {
    const bool on = !chosen(settings, row, now);
    switch (row) {
    case Always::Workspace:
      settings.workspace.reset();
      settings.workspaceName.clear();
      settings.output.clear();
      if (on) {
        if (now.workspaceName.empty()) {
          settings.workspace = now.workspace;
        } else {
          settings.workspaceName = now.workspaceName;
        }
        settings.output = now.output;
      }
      break;
    case Always::Size:
      settings.width = on ? std::optional(now.width) : std::nullopt;
      settings.height = on ? std::optional(now.height) : std::nullopt;
      break;
    case Always::Place:
      settings.position = on ? std::optional(WindowRuleSettings::Position{.x = now.x, .y = now.y}) : std::nullopt;
      break;
    case Always::Float:
      settings.floating = on ? std::optional(true) : std::nullopt;
      if (!on) {
        // Only a floating window has a size and a place of its own, or stays on top.
        settings.width.reset();
        settings.height.reset();
        settings.position.reset();
        settings.pinned.reset();
      }
      return settings;
    case Always::OnTop:
      settings.pinned = on ? std::optional(true) : std::nullopt;
      break;
    }
    if (on && row != Always::Workspace) {
      settings.floating = true;
    }
    return settings;
  }

  Size sizeOf(const WindowRuleSettings& settings) {
    return settings.fullscreen == true      ? Size::FullScreen
        : settings.maximize == true         ? Size::FillsSpace
        : settings.width || settings.height ? Size::Own
                                            : Size::AppDecides;
  }

  WindowRuleSettings withSize(WindowRuleSettings settings, Size size, std::int32_t width, std::int32_t height) {
    settings.fullscreen = size == Size::FullScreen ? std::optional(true) : std::nullopt;
    settings.maximize = size == Size::FillsSpace ? std::optional(true) : std::nullopt;
    settings.width = size == Size::Own ? std::optional(width) : std::nullopt;
    settings.height = size == Size::Own ? std::optional(height) : std::nullopt;
    if (size == Size::Own) {
      settings.floating = true;
    }
    return settings;
  }

} // namespace shell::window_menu
