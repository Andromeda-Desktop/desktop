#include "shell/chrome_windows.h"

#include "compositors/compositor_platform.h"
#include "shell/switcher/window_switcher_membership.h"

#include <algorithm>

namespace shell {

  std::vector<ChromeRect> chromeWindowRects(const CompositorPlatform& platform, wl_output* output) {
    const auto workspaces = platform.workspaces(output);
    const auto active = std::ranges::find_if(workspaces, [](const Workspace& w) { return w.active; });
    if (active == workspaces.end()) {
      return {};
    }

    const WaylandOutput* wlOut = platform.findOutputByWl(output);
    const auto originX = static_cast<float>(wlOut != nullptr ? wlOut->logicalX : 0);
    const auto originY = static_cast<float>(wlOut != nullptr ? wlOut->logicalY : 0);

    std::vector<ChromeRect> rects;
    for (const auto& assignment : platform.workspaceWindowAssignments(output)) {
      if (assignment.minimizeState.has_value() && assignment.minimizeState->minimized) {
        continue;
      }
      if (!switcher_membership::workspaceKeyMatchesAssignment(assignment.workspaceKey, *active)) {
        continue;
      }
      rects.push_back({
          .x = static_cast<float>(assignment.x) - originX,
          .y = static_cast<float>(assignment.y) - originY,
          .width = static_cast<float>(assignment.width),
          .height = static_cast<float>(assignment.height),
      });
    }
    return rects;
  }

} // namespace shell
