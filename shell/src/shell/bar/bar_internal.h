#pragma once

#include "shell/bar/bar_instance.h"

#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "ui/style.h"

// The bar body's tint alpha: the fixed solid_opacity when set, else the Glass Tint.
[[nodiscard]] inline float barBodyTint(const BarConfig& bar) {
  return bar.solidOpacity.value_or(Style::islandGlass().tint);
}
#include <vector>
#include <wayland-client-protocol.h>

namespace bar_detail {

  [[nodiscard]] inline bool barInkFollowsBackdrop(const BarConfig& bar) {
    return ::barInkFollowsBackdrop(bar.islands, barBodyTint(bar), Style::reduceTransparency());
  }

  // The root tone of a bar whose ink follows the backdrop, and the scrim of a bare one; other bars keep their glass tone.
  void applyBackdropInk(BarInstance& instance);

  // Hover highlight: peak fill alpha of the widget-foreground tint, and the cross-axis inset
  // (logical px, content-scaled) of per-member pills inside capsule groups.
  constexpr float kWidgetHoverFillAlpha = 0.1F;
  // What a held button adds to it: the next step of the fill ladder.
  constexpr float kWidgetPressFillAlpha = 0.06F;
  constexpr float kGroupHoverCrossInset = 2.0F;

  [[nodiscard]] inline bool barConfigUsesSlideSurface(const BarConfig& cfg) noexcept {
    return !shell::chromeReservesEdge(cfg.hide);
  }

  [[nodiscard]] inline bool barSupportsSlideBehavior(const BarConfig& cfg) noexcept {
    return barConfigUsesSlideSurface(cfg);
  }

  // Islands leave and return one by one; any other bar moves as one piece.
  [[nodiscard]] inline bool barHidesByIsland(const BarConfig& cfg) noexcept {
    return cfg.islands && barConfigUsesSlideSurface(cfg);
  }

  [[nodiscard]] inline int barAutoHideEdgeGutter(const BarConfig& cfg) noexcept {
    if (!barConfigUsesSlideSurface(cfg) || cfg.marginEdge <= 0) {
      return 0;
    }
    return cfg.marginEdge;
  }

  struct BarSurfaceSpec {
    std::int32_t marginTop = 0;
    std::int32_t marginRight = 0;
    std::int32_t marginBottom = 0;
    std::int32_t marginLeft = 0;
    std::uint32_t surfaceWidth = 0;
    std::uint32_t surfaceHeight = 0;
    std::int32_t exclusiveZone = 0;
  };

  struct BarVisualGeometry {
    float x = 0.0F;
    float y = 0.0F;
    float width = 0.0F;
    float height = 0.0F;
  };

  BarVisualGeometry computeBarVisualGeometry(
      const BarConfig& cfg, const ShadowStyle&shadow, float surfaceWidth, float surfaceHeight,
      float innerSurfaceExtension = 0.0F
  );
  [[nodiscard]] std::string activeWorkspaceId(const std::vector<Workspace>& workspaces);
  bool pointInsideNode(const Node* node, float sceneX, float sceneY);
  // Extends an area's hit target across the bar; the second one does it for all nodes below `node` too.
  void applyBarNodeHitTarget(Node* node, const Node* slot, bool isVertical);
  void applyBarWidgetHitTargets(Node* node, const Node* slot, bool isVertical);
  Widget* widgetAtPoint(const std::vector<std::unique_ptr<Widget>>& widgets, float sceneX, float sceneY);
  Widget* widgetAtPoint(const BarInstance& instance, float sceneX, float sceneY);
  std::pair<float, float> surfaceOriginForOutputLocal(const BarInstance& instance, const WaylandOutput& outputInfo);
  void suppressTooltipForOpenPanel(std::string_view panelId);
  // only: limit the search to that one island.
  std::optional<std::array<float, 4>>
  islandRectAt(const BarInstance& instance, float sx, float sy, const Box* only = nullptr);
  // The lane (start 0, center 1, end 2) of the shown island under the point.
  [[nodiscard]] std::optional<std::size_t> islandLaneAt(const BarInstance& instance, float sx, float sy);
  // The rect a panel opens from on a bar with no islands (Windows and macOS layouts): the widget's hover box, or the
  // whole capsule group it belongs to (the status cell). Empty while the widget is hidden.
  [[nodiscard]] std::optional<std::array<float, 4>> widgetSourceRect(const BarInstance& instance, const Widget& widget);
  [[nodiscard]] bool inCenterLane(const BarInstance& instance, const Widget& widget);
  [[nodiscard]] BarSurfaceSpec
  computeBarSurfaceSpec(const BarConfig& barConfig, const ShadowStyle&shadowConfig);
  // The layer-shell zone of a bar that hides: placed from the screen's edge, whatever other surfaces keep.
  inline constexpr std::int32_t kBarPlacedFromScreenEdge = -1;
  // Where the bar stands on `output`, beside the other bars.
  [[nodiscard]] BarSurfaceSpec
  barSurfaceSpecOn(const BarConfig& barConfig, const Config& config, const WaylandOutput& output);
  [[nodiscard]] float barInnerSurfaceExtension(
      const BarConfig& cfg, const ShadowStyle&shadow, float surfaceWidth, float surfaceHeight
  );
  void applyBarShadowStyle(
      BarInstance& instance, const ShadowStyle&shadowConfig, float surfaceWidth, float surfaceHeight
  );
  float barMainPadding(const BarConfig& config);
  float barMainPaddingEnd(const BarConfig& config);
  void layoutBarIslands(BarInstance& instance, bool isVertical);

  // A lane's widgets: 0 start, 1 center, 2 end.
  [[nodiscard]] const std::vector<std::unique_ptr<Widget>>& barLaneWidgets(const BarInstance& instance, std::size_t lane);
  // A run of a lane's widgets between island breaks, as the widget index range [first, last).
  struct BarLaneSegment {
    std::size_t first = 0;
    std::size_t last = 0;
  };
  // The lane's islands: split at every shown island_break, so one segment when no break is shown.
  [[nodiscard]] std::vector<BarLaneSegment> barLaneSegments(const BarInstance& instance, std::size_t lane);
  // How far the lane's first and last islands reach past its widgets. An end with a whole island's widget has none.
  struct BarLaneOverhang {
    float start = 0.0F;
    float end = 0.0F;
  };
  [[nodiscard]] BarLaneOverhang barLaneOverhang(const BarInstance& instance, std::size_t lane);
  // Shows or hides each island_break of the lanes and sizes it so the islands it separates sit islandGap apart.
  void resolveIslandBreaks(BarInstance& instance, Renderer& renderer, float areaW, float areaH);
  // Adds extra islands until every island_break of the bar has one.
  void ensureExtraIslands(BarInstance& instance, bool withShadows);
  InputArea* tooltipAreaForHover(BarInstance& instance, InputArea* hoveredArea);

} // namespace bar_detail
