#include "shell/chrome_edges.h"

#include "config/config_service.h"
#include "shell/bar/bar_reserved_zone.h"
#include "shell/dock/dock_geometry.h"
#include "wayland/wayland_connection.h"

#include <algorithm>

namespace shell {

  ChromeEdges chromeEdges(const Config& config, const WaylandOutput& output) {
    ChromeEdges edges;
    const float uiScale = config.accessibility.uiScale;
    for (const auto& base : config.bars) {
      const BarConfig bar = ConfigService::resolveForOutput(base, output, uiScale);
      if (!bar.enabled || !chromeReservesEdge(bar.hide)) {
        continue;
      }
      std::int32_t& edge = bar.position == "bottom" ? edges.bottom
          : bar.position == "left"                  ? edges.left
          : bar.position == "right"                 ? edges.right
                                                    : edges.top;
      edge += reservedBarEdgeDistance(bar, config.shell.shadow);
    }
    const DockConfig dock = ConfigService::resolveForOutput(config.dock, output, uiScale);
    if (dock.enabled) {
      const auto geometry = dock::computeSurfaceGeometry(
          dock, config.shell.shadow, 0, false, output.effectiveLogicalWidth(), output.effectiveLogicalHeight()
      );
      if (geometry.exclusiveZone > 0) {
        switch (dock.position) {
        case DockEdge::Top:
          edges.top += geometry.exclusiveZone + std::max(0, geometry.marginTop);
          break;
        case DockEdge::Bottom:
          edges.bottom += geometry.exclusiveZone + std::max(0, geometry.marginBottom);
          break;
        case DockEdge::Left:
          edges.left += geometry.exclusiveZone + std::max(0, geometry.marginLeft);
          break;
        case DockEdge::Right:
          edges.right += geometry.exclusiveZone + std::max(0, geometry.marginRight);
          break;
        }
      }
    }
    return edges;
  }

} // namespace shell
