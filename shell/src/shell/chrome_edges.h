#pragma once

#include "util/chrome_hiding.h"

#include <cstdint>

struct Config;
struct BarConfig;
struct WaylandOutput;
enum class DockEdge : std::uint8_t;
struct wl_output;
struct wl_surface;

namespace shell {

  struct ChromeEdges {
    std::int32_t left = 0;
    std::int32_t top = 0;
    std::int32_t right = 0;
    std::int32_t bottom = 0;
  };

  // The rows and columns of an output that the bars and the dock keep for themselves.
  [[nodiscard]] ChromeEdges chromeEdges(const Config& config, const WaylandOutput& output);

  // What they cover while no window is in their way, less what they keep: a bar that hides only when covered stands on
  // the desktop but reserves nothing, so what lies on the desktop leaves this room itself.
  [[nodiscard]] ChromeEdges unreservedRestingEdges(const Config& config, const WaylandOutput& output);

  // `along` is the pointer's place on the output, along the bar.
  struct PointerOnBar {
    BarPointer event;
    wl_surface* surface;
    wl_output* output;
    DockEdge edge;
    float along;
  };

  [[nodiscard]] DockEdge edgeOf(const BarConfig& bar);

  // A dock on `edge` of its own that leaves the screen, so a pointer there may be on its way to it.
  [[nodiscard]] bool dockHidesOn(const Config& config, const WaylandOutput& output, DockEdge edge);

  // How deep the bars that reserve nothing reach in from `edge`: a dock on that edge stands past them.
  [[nodiscard]] std::int32_t hidingBarDepth(const Config& config, const WaylandOutput& output, DockEdge edge);

  // What the bars other than `bar` keep: a bar that hides is placed from the screen's own edges, clear of these.
  [[nodiscard]] ChromeEdges otherBarEdges(const Config& config, const WaylandOutput& output, const BarConfig& bar);

} // namespace shell
