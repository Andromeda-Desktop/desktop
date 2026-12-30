#pragma once

#include "compositors/compositor_platform.h"

#include <algorithm>
#include <optional>
#include <string>
#include <utility>

// The window the bar speaks of. A panel, the launcher or a menu takes the keyboard, and the compositor then reports no
// window in use; the user has not left theirs, so the bar goes on naming it while it is still there to see. It is gone
// once it closes, is minimized or its workspace leaves the screen.
class FrontWindow {
public:
  struct Front {
    std::optional<ActiveToplevel> toplevel;
    std::optional<std::string> windowId;
  };

  [[nodiscard]] const Front& update(const CompositorPlatform& platform) {
    if (auto active = platform.activeToplevel(); active.has_value()) {
      auto id = platform.focusedCompositorWindowId();
      // The compositor names the window on a second channel, where it can be out of use a step earlier.
      if (!id.has_value() && m_front.toplevel.has_value() && m_front.toplevel->handle == active->handle) {
        id = m_front.windowId;
      }
      m_front = {.toplevel = std::move(active), .windowId = std::move(id)};
    } else if (!stillInView(platform)) {
      m_front = {};
    }
    return m_front;
  }

private:
  [[nodiscard]] bool stillInView(const CompositorPlatform& platform) const {
    if (!m_front.toplevel.has_value() || !m_front.windowId.has_value()
        || !platform.containsWlrToplevelHandle(m_front.toplevel->handle)) {
      return false;
    }
    const auto window = platform.menuWindow(*m_front.windowId);
    if (!window.has_value() || (window->minimizeState.has_value() && window->minimizeState->minimized)) {
      return false;
    }
    const auto workspaces = platform.workspaces();
    return window->pinned || workspaces.empty() || std::ranges::any_of(workspaces, [&](const Workspace& workspace) {
             return workspace.active
                 && (workspace.id == window->workspaceKey
                     || (!workspace.name.empty() && workspace.name == window->workspaceKey));
           });
  }

  Front m_front;
};
