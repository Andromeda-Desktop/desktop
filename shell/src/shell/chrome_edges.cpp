#include "shell/chrome_edges.h"

#include "bar/bar_settings.h"
#include "config/accessibility_settings.h"
#include "config/config_service.h"
#include "config/shadow_settings.h"
#include "dock/dock_in_panel.h"
#include "dock/dock_settings.h"
#include "bar/bar_reserved_zone.h"
#include "dock/dock_geometry.h"
#include "wayland/wayland_connection.h"

#include <algorithm>

namespace shell {

  DockEdge edgeOf(const BarConfig& bar) {
    return bar.position == "bottom" ? DockEdge::Bottom
        : bar.position == "left"    ? DockEdge::Left
        : bar.position == "right"   ? DockEdge::Right
                                    : DockEdge::Top;
  }

  namespace {

    std::int32_t& sideOf(ChromeEdges& edges, DockEdge edge) {
      switch (edge) {
      case DockEdge::Top:
        return edges.top;
      case DockEdge::Bottom:
        return edges.bottom;
      case DockEdge::Left:
        return edges.left;
      case DockEdge::Right:
        return edges.right;
      }
      return edges.bottom;
    }

    template <typename Use> void forEachBar(const Config& config, const WaylandOutput& output, const Use& use) {
      for (const auto& base : bars(config)) {
        const BarConfig bar = barForOutput(base, output, accessibilitySettings(config).uiScale);
        if (bar.enabled) {
          use(bar, reservedBarEdgeDistance(bar, shadowSettings(config)));
        }
      }
    }

    // The edges taken by what `stands` holds for.
    template <typename Stands>
    ChromeEdges edgesOf(const Config& config, const WaylandOutput& output, const Stands& stands) {
      ChromeEdges edges;
      forEachBar(config, output, [&](const BarConfig& bar, std::int32_t depth) {
        if (stands(bar.hide)) {
          sideOf(edges, edgeOf(bar)) += depth;
        }
      });
      DockSettings dock = dockForOutput(dockSettings(config), output, accessibilitySettings(config).uiScale);
      if (!dock.enabled || !stands(dock.hide) || dock::panelHolding(config, output, std::nullopt).has_value()) {
        return edges;
      }
      // Measured as a dock that stays: a hiding one says it reserves nothing.
      dock.hide = ChromeHiding::Never;
      const auto geometry = dock::computeSurfaceGeometry(
          dock, shadowSettings(config), 0, false, output.effectiveLogicalWidth(), output.effectiveLogicalHeight()
      );
      const std::int32_t margin = dock.position == DockEdge::Top ? geometry.marginTop
          : dock.position == DockEdge::Bottom                    ? geometry.marginBottom
          : dock.position == DockEdge::Left                      ? geometry.marginLeft
                                                                 : geometry.marginRight;
      std::int32_t& edge = sideOf(edges, dock.position);
      edge += geometry.exclusiveZone + std::max(0, margin);
      forEachBar(config, output, [&](const BarConfig& bar, std::int32_t depth) {
        if (!stands(bar.hide) && edgeOf(bar) == dock.position) {
          edge += depth; // the dock stands past it (hidingBarDepth)
        }
      });
      return edges;
    }

  } // namespace

  bool dockHidesOn(const Config& config, const WaylandOutput& output, DockEdge edge) {
    const DockSettings dock = dockForOutput(dockSettings(config), output, accessibilitySettings(config).uiScale);
    return dock.enabled && dock.position == edge && !chromeReservesEdge(dock.hide)
        && !dock::panelHolding(config, output, std::nullopt).has_value();
  }

  ChromeEdges chromeEdges(const Config& config, const WaylandOutput& output) {
    return edgesOf(config, output, chromeReservesEdge);
  }

  ChromeEdges unreservedRestingEdges(const Config& config, const WaylandOutput& output) {
    const ChromeEdges resting =
        edgesOf(config, output, [](ChromeHiding hiding) { return hiding != ChromeHiding::Always; });
    const ChromeEdges reserved = chromeEdges(config, output);
    return {
        .left = std::max(0, resting.left - reserved.left),
        .top = std::max(0, resting.top - reserved.top),
        .right = std::max(0, resting.right - reserved.right),
        .bottom = std::max(0, resting.bottom - reserved.bottom),
    };
  }

  std::int32_t hidingBarDepth(const Config& config, const WaylandOutput& output, DockEdge edge) {
    std::int32_t total = 0;
    forEachBar(config, output, [&](const BarConfig& bar, std::int32_t depth) {
      if (!chromeReservesEdge(bar.hide) && edgeOf(bar) == edge) {
        total += depth;
      }
    });
    return total;
  }

  ChromeEdges otherBarEdges(const Config& config, const WaylandOutput& output, const BarConfig& bar) {
    ChromeEdges edges;
    forEachBar(config, output, [&](const BarConfig& other, std::int32_t depth) {
      if (other.name != bar.name && chromeReservesEdge(other.hide)) {
        sideOf(edges, edgeOf(other)) += depth;
      }
    });
    return edges;
  }

} // namespace shell
