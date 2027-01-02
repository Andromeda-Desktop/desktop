#include "shell/bar/bar.h"
#include "core/input/cursor_shape.h"

#include "shell/bar/bar_internal.h"
#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "config/shadow_settings.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "core/process/process.h"
#include "core/scoped_timer.h"
#include "core/timer_manager.h"
#include "core/ui_phase.h"
#include "idle/idle_inhibitor.h"
#include "ipc/ipc_arg_parse.h"
#include "ipc/ipc_service.h"
#include "render/render_context.h"
#include "render/scene/input_area.h"
#include "bar/bar_corner_shape.h"
#include "shell/bar/bar_fixed_start.h"
#include "bar/bar_reserved_zone.h"
#include "shell/chrome_edges.h"
#include "shell/bar/widget.h"
#include "shell/bar/widget_gesture_defaults.h"
#include "shell/bar/widgets/plugin_widget.h"
#include "shell/bar/widgets/show_desktop_widget.h"
#include "shell/bar/widgets/taskbar_widget.h"
#include "shell/bar/widgets/launcher_widget.h"
#include "shell/bar/widgets/stats_widget.h"
#include "shell/bar/widgets/live_places_widget.h"
#include "shell/bar/widgets/notification_widget.h"
#include "shell/bar/widgets/spacer_widget.h"
#include "shell/bar/widgets/tray_widget.h"
#include "shell/bar/widgets/window_menu_widget.h"
#include "shell/bar/widgets/workspaces_widget.h"
#include "shell/panel/panel_manager.h"
#include "wayland/dsk_surface_client.h"
#include "wayland/glass_surface.h"
#include "ui/surface_shadow.h"
#include "shell/tooltip/tooltip_manager.h"
#include "ui/builders.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/string_utils.h"
#include "wayland/wayland_connection.h"
#include "tokens/island.h"
#include "tokens/island_center.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <linux/input-event-codes.h>
#include <optional>
#include <ranges>
#include <span>
#include <unordered_set>
#include <wayland-client-core.h>
#include <wayland-client-protocol.h>

using namespace bar_detail;

namespace {

  // An icon of the dock's pill stands out of its island while the pointer is on it: what clips the widgets leaves it room.
  float dockIconRoom(const BarConfig& config, bool isVertical) {
    return config.islands && !isVertical ? TaskbarWidget::dockIconOverhang() : 0.0F;
  }

  constexpr float kAutoHideSlideExtraPx = 4.0F;

  // Sizes a run's hover overlays after the capsule geometry is final. Single runs (and plain
  // widgets) get one overlay covering the whole shell; group runs get one pill per member so
  // only the hovered member lights up.
  void placeCapsuleHoverBoxes(
      BarCapsuleRun& run, bool isVertical, float shellW, float shellH, float contentX, float contentY,
      float capsuleRadius, float widgetHoverPadding
  ) {
    if (run.hoverBoxes.empty()) {
      return;
    }
    if (run.container == nullptr) {
      Box* box = run.hoverBoxes.front();
      if (box == nullptr) {
        return;
      }
      box->setPosition(0.0F, 0.0F);
      box->setSize(shellW, shellH);
      box->setRadius(capsuleRadius);
      return;
    }
    const float scale = run.contentScale;
    const float crossInset = kGroupHoverCrossInset * scale;
    // Use the normal per-widget inset, independent of the shared capsule's configurable
    // padding, so grouped and standalone widgets receive the same hover treatment.
    const float mainInset = widgetHoverPadding * scale;
    const float shellMain = isVertical ? shellH : shellW;
    const float shellCross = isVertical ? shellW : shellH;
    const float contentMain = isVertical ? contentY : contentX;
    const float crossExtent = std::max(0.0F, shellCross - 2.0F * crossInset);
    if (run.spec.hoverAsOne) {
      // Every member's overlay covers the whole capsule, so the hovered one lights the group.
      for (Box* box : run.hoverBoxes) {
        if (box != nullptr) {
          box->setPosition(0.0F, 0.0F);
          box->setSize(shellW, shellH);
          box->setRadius(capsuleRadius);
        }
      }
      return;
    }
    for (std::size_t i = 0; i < run.widgets.size() && i < run.hoverBoxes.size(); ++i) {
      // outerNode(), not root(): the outer gesture area is what the run container lays out, so it
      // carries the member's position; root() sits at (0,0) inside it.
      Node* member = run.widgets[i] != nullptr ? run.widgets[i]->outerNode() : nullptr;
      Box* box = run.hoverBoxes[i];
      if (member == nullptr || box == nullptr) {
        continue;
      }
      // Skip hidden members — Flex leaves them at stale (0,0) geometry.
      if (!member->visible() || !member->participatesInLayout()) {
        box->setSize(0.0F, 0.0F);
        continue;
      }
      const float rootStart = contentMain + (isVertical ? member->y() : member->x());
      const float rootExtent = isVertical ? member->height() : member->width();
      const float mainStart = std::max(0.0F, rootStart - mainInset);
      const float mainExtent = std::max(0.0F, std::min(shellMain, rootStart + rootExtent + mainInset) - mainStart);
      if (isVertical) {
        box->setPosition(crossInset, mainStart);
        box->setSize(crossExtent, mainExtent);
      } else {
        box->setPosition(mainStart, crossInset);
        box->setSize(mainExtent, crossExtent);
      }
      const float pillRadius = std::max(0.0F, std::min(box->width(), box->height()) * 0.5F);
      box->setRadius(std::min(pillRadius, std::max(0.0F, capsuleRadius - crossInset)));
    }
  }

  struct CapsuleMemberGeometry {
    std::size_t widgetIndex = 0;
    float x = 0.0F;
    float y = 0.0F;
    float width = 0.0F;
    float height = 0.0F;
    float sliceStart = 0.0F;
    float sliceEnd = 0.0F;

    [[nodiscard]] float mainStart(bool isVertical) const noexcept { return isVertical ? y : x; }
    [[nodiscard]] float mainEnd(bool isVertical) const noexcept {
      return mainStart(isVertical) + (isVertical ? height : width);
    }
  };

  [[nodiscard]] std::vector<CapsuleMemberGeometry>
  capsuleMemberSlices(const BarCapsuleRun& run, bool isVertical, float widgetHoverPadding) {
    std::vector<CapsuleMemberGeometry> members;
    if (run.shell == nullptr) {
      return members;
    }
    members.reserve(run.widgets.size());

    float shellX = 0.0F;
    float shellY = 0.0F;
    Node::absolutePosition(run.shell, shellX, shellY);
    for (std::size_t i = 0; i < run.widgets.size(); ++i) {
      Widget* widget = run.widgets[i];
      Node* root = widget != nullptr ? widget->outerNode() : nullptr;
      if (root == nullptr || !root->visible() || !root->participatesInLayout() || !root->hitTestVisible()) {
        continue;
      }

      float rootX = 0.0F;
      float rootY = 0.0F;
      Node::absolutePosition(root, rootX, rootY);
      members.push_back(
          CapsuleMemberGeometry{
              .widgetIndex = i,
              .x = rootX - shellX,
              .y = rootY - shellY,
              .width = root->width(),
              .height = root->height(),
          }
      );
    }

    const float shellMain = isVertical ? run.shell->height() : run.shell->width();
    for (std::size_t i = 0; i < members.size(); ++i) {
      auto& member = members[i];
      const float memberStart = member.mainStart(isVertical);
      const float memberEnd = member.mainEnd(isVertical);
      const float pad = widgetHoverPadding * run.widgets[member.widgetIndex]->contentScale();
      float before = pad;
      float after = pad;

      if (i > 0) {
        before = std::min(before, std::max(0.0F, (memberStart - members[i - 1].mainEnd(isVertical)) * 0.5F));
      }
      if (i + 1 < members.size()) {
        after = std::min(after, std::max(0.0F, (members[i + 1].mainStart(isVertical) - memberEnd) * 0.5F));
      }

      if (members.size() > 1) {
        if (i == 0) {
          before = after;
        }
        if (i + 1 == members.size()) {
          after = before;
        }
      }
      if (run.hasPaintedCapsuleBackground) {
        if (i == 0) {
          before = std::min(before, std::max(0.0F, memberStart));
        }
        if (i + 1 == members.size()) {
          after = std::min(after, std::max(0.0F, shellMain - memberEnd));
        }
      }
      member.sliceStart = memberStart - before;
      member.sliceEnd = memberEnd + after;
    }
    return members;
  }

  // Extends each member's hit target across the capsule padding and half the gap to its
  // neighbors, so hover/click coverage matches the capsule ink instead of stopping at the
  // content edge. Runs after applyBarWidgetHitTargets (which replaces outsets each layout).
  void extendCapsuleHitTargets(std::vector<BarCapsuleRun>& runs, bool isVertical, float widgetHoverPadding) {
    for (auto& run : runs) {
      if (run.shell == nullptr || run.hoverBoxes.empty()) {
        continue;
      }

      // Single runs (capsule or ghost pill): the hover overlay rect is the hit region.
      if (run.container == nullptr) {
        Widget* widget = !run.widgets.empty() ? run.widgets.front() : nullptr;
        Box* box = run.hoverBoxes.front();
        auto* area = widget != nullptr ? widget->outerNode() : nullptr;
        if (area == nullptr || box == nullptr || !area->visible() || !area->participatesInLayout()) {
          continue;
        }
        const float areaStart = isVertical ? area->y() : area->x();
        const float areaEnd = areaStart + (isVertical ? area->height() : area->width());
        const float boxStart = isVertical ? box->y() : box->x();
        const float boxEnd = boxStart + (isVertical ? box->height() : box->width());
        auto outset = area->hitTestOutset();
        if (isVertical) {
          outset.top += std::max(0.0F, areaStart - boxStart);
          outset.bottom += std::max(0.0F, boxEnd - areaEnd);
        } else {
          outset.left += std::max(0.0F, areaStart - boxStart);
          outset.right += std::max(0.0F, boxEnd - areaEnd);
        }
        area->setHitTestOutset(outset);
        continue;
      }

      // Tile only laid-out members; hidden ones keep stale geometry, and members clipped out of a
      // collapsed accordion are input-suppressed so their slice belongs to the visible member.
      const auto laidOut = capsuleMemberSlices(run, isVertical, widgetHoverPadding);
      const float shellMain = isVertical ? run.shell->height() : run.shell->width();
      float minSliceStart = 0.0F;
      float maxSliceEnd = shellMain;
      for (const auto& member : laidOut) {
        const std::size_t i = member.widgetIndex;
        Node* area = run.widgets[i]->outerNode();
        const float memberStart = member.mainStart(isVertical);
        const float memberEnd = member.mainEnd(isVertical);
        const float sliceStart = member.sliceStart;
        const float sliceEnd = member.sliceEnd;
        minSliceStart = std::min(minSliceStart, sliceStart);
        maxSliceEnd = std::max(maxSliceEnd, sliceEnd);

        auto outset = area->hitTestOutset();
        const float before = std::max(0.0F, memberStart - sliceStart);
        const float after = std::max(0.0F, sliceEnd - memberEnd);
        if (isVertical) {
          outset.top += before;
          outset.bottom += after;
        } else {
          outset.left += before;
          outset.right += after;
        }
        area->setHitTestOutset(outset);
      }
      auto shellOutset = run.shell->hitTestOutset();
      if (isVertical) {
        shellOutset.top += std::max(0.0F, -minSliceStart);
        shellOutset.bottom += std::max(0.0F, maxSliceEnd - shellMain);
      } else {
        shellOutset.left += std::max(0.0F, -minSliceStart);
        shellOutset.right += std::max(0.0F, maxSliceEnd - shellMain);
      }
      run.shell->setHitTestOutset(shellOutset);
    }
  }


} // namespace

namespace bar_detail {

  void applyBackdropInk(BarInstance& instance) {
    if (instance.scrim == nullptr || instance.sceneRoot == nullptr) {
      return;
    }
    const bool follows = barInkFollowsBackdrop(instance.barConfig);
    const bool bare = barIsBare(instance.barConfig);
    if (follows) {
      applyBackdropTone(*instance.sceneRoot, barInkTone(instance.ink, bare));
    }
    // Dark ink stands on the bare wallpaper; a wash behind it would show as a pale band.
    const bool shaded = follows && bare && instance.ink != BarInk::Dark;
    instance.scrim->setVisible(shaded);
    if (!shaded) {
      return;
    }
    const bool fromEnd = instance.barConfig.position == "bottom" || instance.barConfig.position == "right";
    const bool vertical = instance.barConfig.position == "left" || instance.barConfig.position == "right";
    const auto [bounds, profile] =
        bar_scrim::layout(instance.sceneRoot->width(), instance.sceneRoot->height(), vertical, fromEnd);
    instance.scrim->setPosition(bounds.x, bounds.y);
    instance.scrim->setSize(bounds.width, bounds.height);
    const auto stop = [](bar_scrim::Stop value) { return GradientStop{value.at, rgba(0.0F, 0.0F, 0.0F, value.alpha)}; };
    instance.scrim->setStyle(
        RoundedRectStyle{
            .fill = rgba(0.0F, 0.0F, 0.0F, 0.0F),
            .border = rgba(0.0F, 0.0F, 0.0F, 0.0F),
            .fillMode = FillMode::LinearGradient,
            .gradientDirection = vertical ? GradientDirection::Horizontal : GradientDirection::Vertical,
            .gradientStops = {stop(profile[0]), stop(profile[1]), stop(profile[2]), stop(profile[2])},
            .radius = 0.0F,
            .softness = 0.0F,
            .borderWidth = 0.0F,
        }
    );
  }


  [[nodiscard]] BarSurfaceSpec
  computeBarSurfaceSpec(const BarConfig& barConfig, const ShadowStyle&shadowConfig) {
    const bool vertical = (barConfig.position == "left" || barConfig.position == "right");
    const bool isBottom = barConfig.position == "bottom";
    const bool isRight = barConfig.position == "right";
    const std::int32_t mEnds =
        barConfig.islands ? static_cast<std::int32_t>(Tokens::spaceChromeGap) : barConfig.marginEnds;
    const std::int32_t mEdge = barConfig.marginEdge;
    const auto sb = barSurfaceBleed(barConfig, shadowConfig);
    const int edgeGutter = barAutoHideEdgeGutter(barConfig);
    const auto concave = barConcaveShape(barConfig);
    const int insetL = static_cast<int>(std::ceil(std::max(0.0F, concave.logicalInset.left)));
    const int insetT = static_cast<int>(std::ceil(std::max(0.0F, concave.logicalInset.top)));
    const int insetR = static_cast<int>(std::ceil(std::max(0.0F, concave.logicalInset.right)));
    const int insetB = static_cast<int>(std::ceil(std::max(0.0F, concave.logicalInset.bottom)));
    // Reserve room for a concave-corner spike on the inner edge (opaque bar material),
    // in addition to the shadow bleed that renders beyond the spike tips.
    const int concaveBulge = static_cast<int>(std::lround(concave.innerBulge));

    const std::int32_t edgeMargin = barEdgeLayerMargin(barConfig, shadowConfig);

    BarSurfaceSpec spec;
    if (!vertical) {
      spec.marginLeft = std::max(0, mEnds - sb.left - insetL);
      spec.marginRight = std::max(0, mEnds - sb.right - insetR);
      if (isBottom) {
        if (edgeGutter > 0) {
          // Surface reaches the screen edge (no layer margin); the margin is folded
          // into the surface as a gutter on the edge side. Do not add the edge-side
          // bleed here — it lives inside the gutter, not beyond it.
          spec.surfaceHeight = static_cast<std::uint32_t>(sb.up + concaveBulge + barConfig.thickness + edgeGutter);
        } else {
          spec.marginBottom = edgeMargin;
          spec.surfaceHeight =
              static_cast<std::uint32_t>(sb.up + concaveBulge + barConfig.thickness + std::min(mEdge, sb.down));
        }
      } else {
        if (edgeGutter > 0) {
          spec.surfaceHeight = static_cast<std::uint32_t>(sb.down + concaveBulge + barConfig.thickness + edgeGutter);
        } else {
          spec.marginTop = edgeMargin;
          spec.surfaceHeight =
              static_cast<std::uint32_t>(std::min(mEdge, sb.up) + barConfig.thickness + sb.down + concaveBulge);
        }
      }
    } else {
      spec.marginTop = std::max(0, mEnds - sb.up - insetT);
      spec.marginBottom = std::max(0, mEnds - sb.down - insetB);
      if (isRight) {
        if (edgeGutter > 0) {
          spec.surfaceWidth = static_cast<std::uint32_t>(sb.left + concaveBulge + barConfig.thickness + edgeGutter);
        } else {
          spec.marginRight = edgeMargin;
          spec.surfaceWidth =
              static_cast<std::uint32_t>(sb.left + concaveBulge + barConfig.thickness + std::min(mEdge, sb.right));
        }
      } else {
        if (edgeGutter > 0) {
          spec.surfaceWidth = static_cast<std::uint32_t>(sb.right + concaveBulge + barConfig.thickness + edgeGutter);
        } else {
          spec.marginLeft = edgeMargin;
          spec.surfaceWidth =
              static_cast<std::uint32_t>(std::min(mEdge, sb.left) + barConfig.thickness + sb.right + concaveBulge);
        }
      }
    }

    spec.exclusiveZone = shell::chromeReservesEdge(barConfig.hide) ? reservedBarExclusiveZone(barConfig, shadowConfig) : 0;
    return spec;
  }

  BarSurfaceSpec barSurfaceSpecOn(const BarConfig& barConfig, const Config& config, const WaylandOutput& output) {
    BarSurfaceSpec spec = computeBarSurfaceSpec(barConfig, shadowSettings(config));
    if (!shell::chromeReservesEdge(barConfig.hide)) {
      // At zone 0 the compositor would put it past the dock, which leaves the bar's own place free.
      spec.exclusiveZone = kBarPlacedFromScreenEdge;
      const shell::ChromeEdges others = shell::otherBarEdges(config, output, barConfig);
      spec.marginTop += others.top;
      spec.marginRight += others.right;
      spec.marginBottom += others.bottom;
      spec.marginLeft += others.left;
    }
    return spec;
  }

  [[nodiscard]] float barInnerSurfaceExtension(
      const BarConfig& cfg, const ShadowStyle&shadow, float surfaceWidth, float surfaceHeight
  ) {
    const auto base = computeBarSurfaceSpec(cfg, shadow);
    const bool isVertical = (cfg.position == "left" || cfg.position == "right");
    const float current = isVertical ? surfaceWidth : surfaceHeight;
    const auto normal = static_cast<float>(isVertical ? base.surfaceWidth : base.surfaceHeight);
    return std::max(0.0F, current - normal);
  }


  BarVisualGeometry computeBarVisualGeometry(
      const BarConfig& cfg, const ShadowStyle&shadow, float surfaceWidth, float surfaceHeight,
      float innerSurfaceExtension
  ) {
    const auto barThickness = static_cast<float>(cfg.thickness);
    const float marginEnds = cfg.islands ? Tokens::spaceChromeGap : static_cast<float>(cfg.marginEnds);
    const auto marginEdge = static_cast<float>(cfg.marginEdge);
    const bool isBottom = cfg.position == "bottom";
    const bool isRight = cfg.position == "right";
    const bool isVertical = (cfg.position == "left" || cfg.position == "right");
    const auto sbi = barSurfaceBleed(cfg, shadow);
    const auto concave = barConcaveShape(cfg);
    const float insetL = std::ceil(std::max(0.0F, concave.logicalInset.left));
    const float insetT = std::ceil(std::max(0.0F, concave.logicalInset.top));
    const float insetR = std::ceil(std::max(0.0F, concave.logicalInset.right));
    const float insetB = std::ceil(std::max(0.0F, concave.logicalInset.bottom));
    const auto bleedLeft = static_cast<float>(sbi.left);
    const auto bleedRight = static_cast<float>(sbi.right);
    const auto bleedUp = static_cast<float>(sbi.up);
    const auto bleedDown = static_cast<float>(sbi.down);
    // For bottom/right bars the inner edge is the origin side, so the concave spike
    // pushes the body inward by its bulge. Top/left bars grow away from the origin
    // and need no body shift. Gutter (auto-hide) placements derive from the surface
    // size, which already includes the bulge, so they shift automatically.
    const float concaveBulge = concave.innerBulge;

    if (isVertical) {
      // Vertical bar: edge gap is left/right, ends inset is top/bottom.
      const float y = std::min(marginEnds, bleedUp) + insetT;
      float x = isRight ? (bleedLeft + concaveBulge) : std::min(marginEdge, bleedLeft);
      if (const int gutter = barAutoHideEdgeGutter(cfg); gutter > 0) {
        // The gutter equals marginEdge and sits between the screen edge and the bar.
        // Position the bar exactly marginEdge from the edge so it matches the
        // non-auto-hide placement; the edge-side shadow bleeds into the gutter.
        if (isRight) {
          x = surfaceWidth - static_cast<float>(gutter) - barThickness;
        } else {
          x = static_cast<float>(gutter);
        }
      } else if (isRight) {
        x += innerSurfaceExtension;
      }
      return {
          .x = x,
          .y = y,
          .width = barThickness,
          .height = surfaceHeight - y - std::min(marginEnds, bleedDown) - insetB,
      };
    }

    // Horizontal bar: edge gap is top/bottom, ends inset is left/right.
    const float x = std::min(marginEnds, bleedLeft) + insetL;
    float y = isBottom ? (bleedUp + concaveBulge) : std::min(marginEdge, bleedUp);
    if (const int gutter = barAutoHideEdgeGutter(cfg); gutter > 0) {
      if (isBottom) {
        y = surfaceHeight - static_cast<float>(gutter) - barThickness;
      } else {
        y = static_cast<float>(gutter);
      }
    } else if (isBottom) {
      y += innerSurfaceExtension;
    }
    return {
        .x = x,
        .y = y,
        .width = surfaceWidth - x - std::min(marginEnds, bleedRight) - insetR,
        .height = barThickness,
    };
  }


} // namespace

namespace {

  std::pair<float, float> computeAutoHideHiddenDelta(
      bool isVertical, bool isBottom, bool isRight, float w, float h, float contentLeft, float contentTop,
      float contentRight, float contentBottom
  ) {
    const float k = kAutoHideSlideExtraPx;
    if (!isVertical) {
      if (isBottom) {
        return {0.0F, (h - contentTop) + k};
      }
      return {0.0F, -(contentBottom + k)};
    }
    if (isRight) {
      return {(w - contentLeft) + k, 0.0F};
    }
    return {-(contentRight + k), 0.0F};
  }


} // namespace

namespace bar_detail {

  void applyBarShadowStyle(
      BarInstance& instance, const ShadowStyle&shadowConfig, float surfaceWidth, float surfaceHeight
  ) {
    if (instance.shadow == nullptr) {
      return;
    }
    if (instance.barConfig.islands) {
      instance.shadow->setVisible(false);
      instance.islandShadowOffset = shadowDirectionOffset(shadowConfig.direction);
      instance.islandShadowStyle = ui::surface_shadow::style(
          shadowConfig, barBodyTint(instance.barConfig),
          ui::surface_shadow::Shape{}
      );
      return;
    }

    const auto concave = barConcaveShape(instance.barConfig);
    const float innerSurfaceExtension =
        barInnerSurfaceExtension(instance.barConfig, shadowConfig, surfaceWidth, surfaceHeight);
    const auto barVisual =
        computeBarVisualGeometry(instance.barConfig, shadowConfig, surfaceWidth, surfaceHeight, innerSurfaceExtension);
    // Shadow follows the same shape as the background: the body expanded outward by
    // the concave inset into the visual rect, so concave spikes cast a matching shadow.
    const float barAreaW = barVisual.width + concave.logicalInset.left + concave.logicalInset.right;
    const float barAreaH = barVisual.height + concave.logicalInset.top + concave.logicalInset.bottom;
    const float bgOpacity = barBodyTint(instance.barConfig);
    const auto shadowOff = shadowDirectionOffset(shadowConfig.direction);
    const float shadowX = barVisual.x - concave.logicalInset.left + static_cast<float>(shadowOff.x);
    const float shadowY = barVisual.y - concave.logicalInset.top + static_cast<float>(shadowOff.y);
    RoundedRectStyle shadowStyle = ui::surface_shadow::style(
        shadowConfig, bgOpacity,
        ui::surface_shadow::Shape{
            .corners = concave.corners, .logicalInset = concave.logicalInset, .radius = concave.radii
        }
    );

    const bool panelShadowExclusion = instance.attachedPanelGeometry.has_value()
        && instance.attachedPanelGeometry->width > 0.0F
        && instance.attachedPanelGeometry->height > 0.0F;
    if (panelShadowExclusion) {
      const auto& attached = *instance.attachedPanelGeometry;
      const float convexRadius = std::max(0.0F, attached.cornerRadius);
      const float bulgeRadius = std::max(0.0F, attached.bulgeRadius);
      const std::string_view barPosition = instance.barConfig.position;
      const auto corners = attached_panel::cornerShapes(barPosition);
      const auto pickRadius = [&](CornerShape shape) {
        return shape == CornerShape::Concave ? bulgeRadius : convexRadius;
      };
      shadowStyle.shadowExclusion = true;
      shadowStyle.shadowExclusionOffsetX = shadowX - attached.x;
      shadowStyle.shadowExclusionOffsetY = shadowY - attached.y;
      shadowStyle.shadowExclusionWidth = attached.width;
      shadowStyle.shadowExclusionHeight = attached.height;
      shadowStyle.shadowExclusionCorners = corners;
      shadowStyle.shadowExclusionLogicalInset = attached_panel::logicalInset(barPosition, bulgeRadius);
      shadowStyle.shadowExclusionRadius =
          Radii{pickRadius(corners.tl), pickRadius(corners.tr), pickRadius(corners.br), pickRadius(corners.bl)};
    }

    auto configureShadow = [&](Box* node, float x, float y) {
      if (node == nullptr) {
        return;
      }
      node->setStyle(shadowStyle);
      node->setZIndex(-1);
      node->setPosition(x, y);
      node->setSize(barAreaW, barAreaH);
    };

    instance.shadow->setHitTestVisible(false);
    instance.shadow->setVisible(true);
    configureShadow(instance.shadow, shadowX, shadowY);

    if (instance.shadowLeftClip != nullptr) {
      instance.shadowLeftClip->setVisible(false);
    }
    if (instance.shadowRightClip != nullptr) {
      instance.shadowRightClip->setVisible(false);
    }
  }


} // namespace

namespace {

  bool startIsFixed(const BarInstance& instance) {
    const BarConfig& bar = instance.barConfig;
    return !bar.islands && bar_fixed_start::applies(bar.startWidgets, bar.centerWidgets);
  }

  // The room of the clock between the pills of the center lane.
  const Node* clockRoomOf(const BarInstance& instance) {
    for (const auto& widget : instance.centerWidgets) {
      const auto* spacer = dynamic_cast<const SpacerWidget*>(widget.get());
      if (spacer != nullptr && spacer->keepsClockRoom() && spacer->root() != nullptr && spacer->root()->visible()) {
        return spacer->root();
      }
    }
    return nullptr;
  }

  // Placement: a widget changed its size and keeps its laid-out content, so the bar puts its widgets in their places
  // and lays out only those whose room changed.
  // DirtyWidgets: only widgets dirtied by requestUpdate() run layout(); others keep their laid-out content.
  enum class BarPass : std::uint8_t { Layout, DirtyWidgets, Placement };

  // Which side of the clock has no pill at all, because the user turned it off: -1 before it, 1 after it, 0 neither or
  // both. A pill with nothing to say still counts: its room stays, so the clock does not move during the day.
  int sideTurnedOff(const BarInstance& instance, const Node* clock) {
    std::array<bool, 2> has{false, false};
    std::size_t side = 0;
    for (const auto& widget : instance.centerWidgets) {
      if (widget->root() == clock) {
        side = 1;
      } else if (dynamic_cast<const SpacerWidget*>(widget.get()) == nullptr) {
        has[side] = true;
      }
    }
    return has[0] == has[1] ? 0 : has[0] ? 1 : -1;
  }

  // The app's island gives way to the clock: its name is cut, then left out, before the clock loses its room.
  template <typename LayoutForRoom>
  void fitAppPill(BarInstance& instance, float barAreaW, float padding, const LayoutForRoom& layoutForRoom) {
    const auto appIn = [](const std::unique_ptr<Widget>& widget) { return dynamic_cast<ActiveWindowWidget*>(widget.get()); };
    const auto it = std::ranges::find_if(instance.startWidgets, [&](const auto& widget) { return appIn(widget) != nullptr; });
    if (!instance.barConfig.islands || it == instance.startWidgets.end() || clockRoomOf(instance) != nullptr) {
      return;
    }
    const float spacing = static_cast<float>(instance.barConfig.widgetSpacing);
    const auto extent = [spacing](const std::vector<std::unique_ptr<Widget>>& widgets, const Widget* skip) {
      float total = 0.0F;
      const Widget* before = nullptr;
      for (const auto& widget : widgets) {
        if (widget->root() == nullptr || !widget->root()->visible()) {
          continue;
        }
        total += widget.get() == skip ? 0.0F : widget->layoutBoundsNode()->width();
        total += before != nullptr && !before->noGapAroundMe() && !widget->noGapAroundMe() ? spacing : 0.0F;
        before = widget.get();
      }
      return total;
    };
    const float scale = instance.barConfig.scale;
    const float gap = Tokens::componentIslandGap * scale;
    const float half = barAreaW * 0.5F;
    const float after = half - 2.0F * padding - extent(instance.endWidgets, nullptr) - gap;
    // Past the middle the clock has stepped aside, toward this pill (Bar::centerIslandSpace).
    const float least = kCenterIslandLeastWidth * scale * 0.5F;
    const float clock =
        after >= least ? std::min(after, Tokens::componentIslandCenterRestWidth * scale * 0.5F) : 2.0F * least - after;
    ActiveWindowWidget* app = appIn(*it);
    const float room = half - clock - gap - 2.0F * padding - extent(instance.startWidgets, app);
    layoutForRoom(*app, app->setWidthLimit(std::max(1.0F, room)));
  }

  // The dock's pill may grow up to the islands in the middle, whose room it leaves whole whether they speak or not; the
  // apps past that wait behind its "+N".
  template <typename LayoutForRoom>
  void fitDockPill(BarInstance& instance, float barAreaW, float padding, const LayoutForRoom& layoutForRoom) {
    const auto dockIn = [](const std::unique_ptr<Widget>& widget) {
      auto* apps = dynamic_cast<TaskbarWidget*>(widget.get());
      return apps != nullptr && apps->isDock() ? apps : nullptr;
    };
    const auto it = std::ranges::find_if(instance.startWidgets, [&](const auto& widget) { return dockIn(widget) != nullptr; });
    if (it == instance.startWidgets.end()) {
      return;
    }
    TaskbarWidget* dock = dockIn(*it);
    const float scale = instance.barConfig.scale;
    const float spacing = static_cast<float>(instance.barConfig.widgetSpacing);
    const auto extent = [&](std::span<const std::unique_ptr<Widget>> widgets, const Widget* skip) {
      float total = 0.0F;
      const Widget* before = nullptr;
      for (const auto& widget : widgets) {
        if (widget->root() == nullptr || !widget->root()->visible()) {
          continue;
        }
        total += widget.get() == skip ? 0.0F : widget->layoutBoundsNode()->width();
        total += before != nullptr && !before->noGapAroundMe() && !widget->noGapAroundMe() ? spacing : 0.0F;
        before = widget.get();
      }
      return total;
    };
    // The clock stands in the middle and the shorter side beside it gets the length of the longer one, as the center lane
    // does below: past that the start lane is cut off.
    float center = extent(instance.centerWidgets, nullptr);
    if (const Node* clock = clockRoomOf(instance); clock != nullptr && sideTurnedOff(instance, clock) == 0) {
      const auto at = std::ranges::find(instance.centerWidgets, clock, [](const auto& widget) -> const Node* { return widget->root(); });
      const BarLaneOverhang past = barLaneOverhang(instance, 1);
      const float before = past.start + extent(std::span(instance.centerWidgets.begin(), at), nullptr) + instance.clockMiddle;
      const float after = extent(std::span(at, instance.centerWidgets.end()), nullptr) - instance.clockMiddle + past.end;
      center = 2.0F * std::max(before, after);
    }
    // The room of a clock at rest: no app folds behind "+N" for a card that is open for a moment.
    const float middle = std::max(Tokens::componentIslandCenterRestWidth * scale, center - instance.clockGrown);
    const float room = (barAreaW - middle) * 0.5F - Tokens::componentIslandGap * scale - padding
        - extent(instance.startWidgets, dock);
    layoutForRoom(*dock, dock->setStripRoom(std::max(1.0F, room - dock->endRoom())));
  }

  void layoutBarSections(
      BarInstance& instance, Renderer& renderer, float barAreaW, float barAreaH, float padding, bool isVertical,
      BarPass pass
  ) {
    const float slotCross = isVertical ? barAreaW : barAreaH;

    // Capsule cross-size is a fraction of the bar thickness (capsule_thickness), the same for every capsule
    // regardless of per-widget content scale. The max() guard keeps a thin bar from yielding a 0px capsule.
    const float capsuleCross = std::max(1.0F, std::round(slotCross * instance.barConfig.capsuleThickness));

    bool contentLaidOut = pass == BarPass::Layout;
    auto layoutWidgets = [&](std::vector<std::unique_ptr<Widget>>& widgets) {
      for (auto& widget : widgets) {
        const bool dirty = pass == BarPass::Layout || widget->consumeBarLayoutDirty();
        if (pass == BarPass::Layout) {
          (void)widget->consumeBarLayoutDirty();
        }
        if (!dirty) {
          continue;
        }
        if (auto* bell = dynamic_cast<NotificationWidget*>(widget.get())) {
          bell->setCapsuleCross(capsuleCross);
        }
        if (auto* tray = dynamic_cast<TrayWidget*>(widget.get())) {
          tray->setCapsuleCross(capsuleCross);
        }
        if (auto* desktop = dynamic_cast<ShowDesktopWidget*>(widget.get())) {
          const bool last = !instance.endWidgets.empty() && widget == instance.endWidgets.back();
          desktop->setRoomAfter(last ? std::optional(barMainPaddingEnd(instance.barConfig)) : std::nullopt);
          const bool first = !instance.startWidgets.empty() && widget == instance.startWidgets.front();
          desktop->setRoomBefore(first ? std::optional(barMainPadding(instance.barConfig)) : std::nullopt);
        }
        if (widget->root() != nullptr) {
          widget->layout(renderer, barAreaW, barAreaH);
          contentLaidOut = true;
        }
      }
    };
    if (pass != BarPass::Placement) {
      layoutWidgets(instance.startWidgets);
      layoutWidgets(instance.centerWidgets);
      layoutWidgets(instance.endWidgets);
    }
    const auto layoutForRoom = [&](Widget& widget, bool roomChanged) {
      if (pass == BarPass::Layout || roomChanged) {
        widget.layout(renderer, barAreaW, barAreaH);
        contentLaidOut = true;
      }
    };

    if (!isVertical) {
      const auto sectionWidth = [padding](const std::vector<std::unique_ptr<Widget>>& widgets, const Widget* skip,
                                           std::optional<float> gap = std::nullopt) {
        float width = 0.0F;
        for (const auto& w : widgets) {
          if (w.get() != skip && w->root() != nullptr && w->root()->visible()) {
            width += w->root()->width() + gap.value_or(padding);
          }
        }
        return width;
      };
      // A centre task strip takes the room the centred centre section can grow to before it reaches the start or end
      // section; the strip folds what does not fit. The Windows taskbar does not centre: Start keeps one place, and the
      // strip runs from there to the end section.
      const bool startFixed = startIsFixed(instance);
      for (auto& widget : instance.centerWidgets) {
        auto* taskbar = dynamic_cast<TaskbarWidget*>(widget.get());
        if (taskbar == nullptr || taskbar->root() == nullptr) {
          continue;
        }
        const float gap = taskbar->minMenuRoom() > 0.0F || startFixed
            ? static_cast<float>(instance.barConfig.widgetSpacing)
            : padding;
        const float sides = std::max(sectionWidth(instance.startWidgets, nullptr, gap),
                                     sectionWidth(instance.endWidgets, nullptr, gap));
        const auto room = [&] {
          return barAreaW - 2.0F * padding - 2.0F * sides - sectionWidth(instance.centerWidgets, taskbar, gap) - padding;
        };
        for (const auto& item : instance.centerWidgets) {
          if (auto* search = dynamic_cast<LauncherWidget*>(item.get()); search && item->configName() == "search_pill") {
            const float full = room() + search->width() - search->searchWidth();
            layoutForRoom(
                *search,
                search->compactSearch(startFixed ? bar_fixed_start::compactSearch(barAreaW, instance.barConfig.scale)
                                                 : taskbar->minMenuRoom() > 0.0F && full < taskbar->minMenuRoom())
            );
          }
        }
        if (startFixed) {
          const float heads = sectionWidth(instance.centerWidgets, taskbar, gap);
          const auto fixed = bar_fixed_start::layout(barAreaW, heads, instance.barConfig.scale);
          instance.fixedStart = fixed.start;
          // The stats take the first place, once there is one for the live things too. The bar may have either alone: one
          // turned off in Settings stays in the lane without a widget.
          const bool numbersToo = std::ranges::any_of(instance.startWidgets, [](const auto& item) {
            return dynamic_cast<const StatsWidget*>(item.get()) != nullptr;
          });
          const bool stats = numbersToo && fixed.places >= static_cast<int>(instance.startWidgets.size());
          for (auto& item : instance.startWidgets) {
            if (auto* live = dynamic_cast<LivePlacesWidget*>(item.get()); live != nullptr) {
              layoutForRoom(*live, live->setPlaces(fixed.dot ? 1 : fixed.places - (stats ? 1 : 0), fixed.dot));
            } else if (auto* numbers = dynamic_cast<StatsWidget*>(item.get()); numbers != nullptr) {
              layoutForRoom(*numbers, numbers->takePlace(stats));
            }
          }
        }
        const float stripRoom = startFixed
            ? barAreaW - instance.fixedStart - sectionWidth(instance.centerWidgets, taskbar, gap) - gap
                - barMainPaddingEnd(instance.barConfig) - sectionWidth(instance.endWidgets, nullptr, gap)
            : room();
        layoutForRoom(*taskbar, taskbar->setStripRoom(std::max(1.0F, stripRoom)));
      }
      // App menus in the start section fill the bar up to the center section, or up to the end section when the
      // center is empty.
      for (auto& widget : instance.startWidgets) {
        auto* menu = dynamic_cast<WindowMenuWidget*>(widget.get());
        if (menu == nullptr || menu->root() == nullptr) {
          continue;
        }
        const float center = instance.barConfig.islands
            ? (Tokens::componentIslandCenterRestWidth + 2.0F * Tokens::spaceChromeGap) * instance.barConfig.scale
            : sectionWidth(instance.centerWidgets, nullptr);
        const float edge = center > 0.0F ? (barAreaW - center) * 0.5F : barAreaW - sectionWidth(instance.endWidgets, nullptr);
        if (menu->attached()) {
          if (auto* title = dynamic_cast<ActiveWindowWidget*>(instance.startWidgets.front().get())) {
            const float gap = static_cast<float>(instance.barConfig.widgetSpacing);
            const float available = barAreaW - 2.0F * padding - sectionWidth(instance.endWidgets, nullptr, gap)
                - sectionWidth(instance.startWidgets, title, gap);
            layoutForRoom(*title, title->setWidthLimit(menu->root()->visible() ? std::max(1.0F, available) : 0.0F));
          }
          continue;
        }
        layoutForRoom(
            *menu, menu->setMenuSpace(std::max(1.0F, edge - sectionWidth(instance.startWidgets, menu) - 2.0F * padding))
        );
      }
    }

    // An island has no neighbour to separate at its edges: a spacer with no visible widget on one side adds only an
    // empty strip, so it collapses. Every island_break is an island edge. On a full-width bar a plain spacer at a lane's
    // edge is the user's own inset and stays; a divider there separates nothing and collapses.
    auto collapseEdgeSpacers = [dividersOnly = !instance.barConfig.islands](std::vector<std::unique_ptr<Widget>>& widgets) {
      const auto isBreak = [](const std::unique_ptr<Widget>& w) {
        const auto* spacer = dynamic_cast<SpacerWidget*>(w.get());
        return spacer != nullptr && spacer->isIslandBreak();
      };
      const auto isContent = [](const std::unique_ptr<Widget>& w) {
        return dynamic_cast<SpacerWidget*>(w.get()) == nullptr && w->root() != nullptr && w->root()->visible();
      };
      for (auto begin = widgets.begin(); begin != widgets.end();) {
        const auto end = std::find_if(begin, widgets.end(), isBreak);
        const auto first = std::find_if(begin, end, isContent);
        const auto last = std::find_if(std::make_reverse_iterator(end), std::make_reverse_iterator(begin), isContent).base();
        for (auto it = begin; it != end; ++it) {
          const auto* spacer = dynamic_cast<SpacerWidget*>(it->get());
          if (spacer != nullptr && (*it)->root() != nullptr && (spacer->isDivider() || !dividersOnly)) {
            (*it)->root()->setVisible(first != end && it > first && it < last);
          }
        }
        begin = end == widgets.end() ? end : std::next(end);
      }
    };
    collapseEdgeSpacers(instance.startWidgets);
    collapseEdgeSpacers(instance.centerWidgets);
    collapseEdgeSpacers(instance.endWidgets);
    resolveIslandBreaks(instance, renderer, barAreaW, barAreaH);
    if (!isVertical) {
      fitDockPill(instance, barAreaW, padding, layoutForRoom);
      fitAppPill(instance, barAreaW, padding, layoutForRoom);
    }

    auto finalizeCapsules = [isVertical, capsuleCross, widgetHoverPadding = Tokens::componentIslandInsetSymbol,
                             &renderer](std::vector<BarCapsuleRun>& runs) {
      for (auto& run : runs) {
        Node* shell = run.shell;
        Box* bg = run.bg;
        Node* content = run.content;
        if (shell == nullptr || bg == nullptr || content == nullptr) {
          continue;
        }
        if (run.container != nullptr) {
          run.container->layout(renderer);
        }

        bool hasVisibleContent = false;
        bool hasCapsuleContent = false;
        for (Widget* widget : run.widgets) {
          if (widget == nullptr || widget->root() == nullptr) {
            continue;
          }
          hasVisibleContent = hasVisibleContent || widget->root()->visible();
          hasCapsuleContent = hasCapsuleContent || widget->shouldShowBarCapsule();
        }
        const bool hasPaintedFill = resolveColorSpec(scaleAlpha(run.spec.fill, run.spec.opacity)).a > 0.0F;
        const bool hasPaintedBorder =
            run.spec.border.has_value() && run.spec.borderWidth > 0.0F && resolveColorSpec(*run.spec.border).a > 0.0F;
        run.hasPaintedCapsuleBackground = hasCapsuleContent && (hasPaintedFill || hasPaintedBorder);

        shell->setVisible(hasVisibleContent);
        const float scale = run.contentScale;
        const float iw = content->width();
        const float ih = content->height();
        auto memberMainPos = [isVertical](const Node* node) { return isVertical ? node->y() : node->x(); };
        auto memberMainExtent = [isVertical](const Node* node) { return isVertical ? node->height() : node->width(); };
        auto clearAccordionSuppression = [&run] {
          for (Widget* widget : run.widgets) {
            if (widget != nullptr) {
              widget->setBarPointerSuppressed(false);
            }
          }
        };
        if (!hasCapsuleContent) {
          shell->setSize(iw, ih);
          if (run.accordionClip != nullptr) {
            run.accordionClip->setPosition(0.0F, 0.0F);
            run.accordionClip->setSize(iw, ih);
          }
          content->setPosition(0.0F, 0.0F);
          bg->setVisible(false);
          bg->setPosition(0.0F, 0.0F);
          bg->setSize(iw, ih);
          placeCapsuleHoverBoxes(run, isVertical, iw, ih, 0.0F, 0.0F, std::min(iw, ih) * 0.5F, widgetHoverPadding);
          // No pill to hover: the group renders full-size, so nothing may stay input-suppressed.
          if (run.accordion) {
            clearAccordionSuppression();
          }
          continue;
        }
        const float pad = run.spec.padding * scale;
        const float padMain = pad;
        const float fullMain = isVertical ? ih : iw;
        // Collapsed accordion: the shell only spans its always-visible member; the rest are clipped
        // out and revealed as the hover progress lerps the main extent up to the full content size.
        const bool accordionStartDir = run.accordion && run.accordionDirection == BarAccordionDirection::Start;
        float revealMain = fullMain;
        if (run.accordion) {
          const Node* visibleMember = nullptr;
          auto laidOut = [](const Widget* widget) {
            const Node* node = widget != nullptr ? widget->outerNode() : nullptr;
            return node != nullptr && node->visible() && node->participatesInLayout() ? node : nullptr;
          };
          if (run.accordionVisibleIndex < run.widgets.size()) {
            visibleMember = laidOut(run.widgets[run.accordionVisibleIndex]);
          }
          if (visibleMember == nullptr) {
            // The configured first member is hidden: anchor on the laid-out member at the pill's fixed edge.
            for (Widget* widget : run.widgets) {
              if (const Node* node = laidOut(widget); node != nullptr) {
                visibleMember = node;
                if (!accordionStartDir) {
                  break;
                }
              }
            }
          }
          if (visibleMember != nullptr) {
            const float visMain = memberMainExtent(visibleMember);
            const float progress = std::clamp(run.accordionProgress, 0.0F, 1.0F);
            revealMain = visMain + (fullMain - visMain) * progress;
          }
          // Match Flex's logical-pixel positions so right-anchored siblings keep a stable rounding phase.
          revealMain = std::ceil(revealMain);
        }
        // Cross-size is the fixed capsuleCross, independent of per-widget content scale: scaling a widget
        // enlarges its glyph/text inside the fixed-height pill rather than resizing the capsule (so a
        // differently scaled member can't grow or split its capsule group). The main axis is content plus
        // per-widget padding, so an icon-only widget reads as a near-circular pill at the default padding
        // and widens as padding increases.
        const float shellMain = revealMain + 2.0F * padMain;
        const float shellCross = capsuleCross;
        const float shellW = isVertical ? shellCross : shellMain;
        const float shellH = isVertical ? shellMain : shellCross;
        // Start-direction accordions pin the content's end edge, so the always-visible last member
        // stays put while the hidden ones unfold off the pill's leading edge.
        const float contentMain = accordionStartDir ? shellMain - padMain - fullMain : padMain;
        const float contentX = isVertical ? (shellW - iw) * 0.5F : contentMain;
        const float contentY = isVertical ? contentMain : (shellH - ih) * 0.5F;
        shell->setSize(shellW, shellH);
        bg->setVisible(true);
        bg->setPosition(0.0F, 0.0F);
        bg->setSize(shellW, shellH);
        if (run.accordionClip != nullptr) {
          // Reveal window: [padMain, padMain + revealMain] in shell coordinates, for both directions.
          if (isVertical) {
            run.accordionClip->setPosition(0.0F, padMain);
            run.accordionClip->setSize(shellCross, revealMain);
          } else {
            run.accordionClip->setPosition(padMain, 0.0F);
            run.accordionClip->setSize(revealMain, shellCross);
          }
          content->setPosition(contentX - (isVertical ? 0.0F : padMain), contentY - (isVertical ? padMain : 0.0F));
        } else {
          content->setPosition(contentX, contentY);
        }
        const Widget* radiusSource = !run.widgets.empty() ? run.widgets.front() : nullptr;
        const float capsuleRadius = radiusSource != nullptr ? radiusSource->resolvedBarCapsuleRadius(shellW, shellH)
                                                            : Style::pillRadius(shellW, shellH);
        bg->setRadius(capsuleRadius);
        if (run.container == nullptr) {
          placeCapsuleHoverBoxes(
              run, isVertical, shellW, shellH, contentX, contentY, capsuleRadius, widgetHoverPadding
          );
        }
        // Members outside the reveal window are clipped out; while collapsed (or collapsing) the
        // non-primary members are pointer-suppressed by reveal window so their hidden slots don't
        // capture clicks. While expanded, every valid layout member stays unsuppressed so hover
        // tracking and member interactions remain active across the reveal animation.
        if (run.accordion) {
          for (Widget* widget : run.widgets) {
            const Node* node = widget != nullptr ? widget->outerNode() : nullptr;
            if (widget == nullptr || node == nullptr || !node->visible() || !node->participatesInLayout()) {
              if (widget != nullptr) {
                widget->setBarPointerSuppressed(false);
              }
              continue;
            }
            if (run.accordionExpanded) {
              widget->setBarPointerSuppressed(false);
            } else {
              const float memberStart = contentMain + memberMainPos(node);
              const float memberEnd = memberStart + memberMainExtent(node);
              const bool memberFullyVisible = memberStart >= padMain - 0.5F && memberEnd <= padMain + revealMain + 0.5F;
              widget->setBarPointerSuppressed(!memberFullyVisible);
            }
          }
        }
      }
    };
    finalizeCapsules(instance.startCapsuleRuns);
    finalizeCapsules(instance.centerCapsuleRuns);
    finalizeCapsules(instance.endCapsuleRuns);

    // When bar touches screen edge, put the padding inside the sections, and extend the hit targets of
    // the first/last widgets to cover the area. So clicking on the screen edge still triggers the widget.
    const float paddingEnd = barMainPaddingEnd(instance.barConfig);
    const bool screenEdgeClick = instance.barConfig.marginEnds == 0 && !instance.barConfig.islands && padding > 0;
    const float paddingInsideSection = screenEdgeClick ? padding : 0.0F;
    const float paddingInsideSectionEnd = screenEdgeClick ? paddingEnd : 0.0F;
    const float contentMainStart = screenEdgeClick ? 0.0F : padding;
    const float contentMainEnd =
        std::max(contentMainStart, (isVertical ? barAreaH : barAreaW) - (screenEdgeClick ? 0.0F : paddingEnd));
    const float contentMainSpan = std::max(0.0F, contentMainEnd - contentMainStart);

    auto configureSlot = [&](Node* slot, float mainOffset, float mainSize) {
      slot->setClipChildren(true);
      const float room = dockIconRoom(instance.barConfig, isVertical);
      slot->setClipOutset(room, 0.0F, 0.0F, room);
      if (isVertical) {
        slot->setPosition(0.0F, mainOffset);
        slot->setSize(slotCross, mainSize);
      } else {
        slot->setPosition(mainOffset, 0.0F);
        slot->setSize(mainSize, slotCross);
      }
    };

    auto configureSection = [&](Flex* section, FlexJustify justify) {
      section->setJustify(justify);
      section->layout(renderer);
    };

    if (screenEdgeClick) {
      if (isVertical) {
        instance.startSection->setPadding(paddingInsideSection, 0.0F, 0.0F, 0.0F);
        instance.endSection->setPadding(0.0F, 0.0F, paddingInsideSectionEnd, 0.0F);
      } else {
        instance.startSection->setPadding(0.0F, 0.0F, 0.0F, paddingInsideSection);
        instance.endSection->setPadding(0.0F, paddingInsideSectionEnd, 0.0F, 0.0F);
      }
    } else {
      instance.startSection->setPadding(0.0F);
      instance.endSection->setPadding(0.0F);
    }

    configureSection(instance.startSection, FlexJustify::Start);
    configureSection(instance.centerSection, FlexJustify::Center);
    configureSection(instance.endSection, FlexJustify::End);

    float centerNaturalMain = isVertical ? instance.centerSection->height() : instance.centerSection->width();
    // The clock stands in the middle of the screen between its pills: the shorter side gets the same length. With one of
    // them turned off, the clock and the other one stand there as a pair.
    float clockShift = 0.0F;
    instance.clockOffset = 0;
    const BarLaneOverhang past = barLaneOverhang(instance, 1);
    if (const Node* room = isVertical ? nullptr : clockRoomOf(instance); room != nullptr) {
      float sectionX = 0.0F;
      float roomX = 0.0F;
      float y = 0.0F;
      Node::absolutePosition(instance.centerSection, sectionX, y);
      Node::absolutePosition(room, roomX, y);
      const float before = roomX - sectionX + instance.clockMiddle;
      const float after = centerNaturalMain - before;
      if (const int off = sideTurnedOff(instance, room); off != 0) {
        // The room ends in a gap on the empty side, which is no part of the pair.
        const float gap = Tokens::componentIslandGap * instance.barConfig.scale;
        const float fromMiddle = (before - after) * 0.5F;
        const float offset = std::round(fromMiddle + (off > 0 ? gap + past.start : -gap - past.end) * 0.5F);
        instance.clockOffset = static_cast<std::int32_t>(offset);
        clockShift = offset - fromMiddle;
      } else {
        clockShift = std::round((after - before) * 0.5F);
        centerNaturalMain = 2.0F * std::max(before, after);
      }
    } else if (past.start != past.end) {
      // The island is in the middle, not its widgets.
      clockShift = std::round((past.start - past.end) * 0.5F);
      centerNaturalMain += 2.0F * std::abs(clockShift);
    }
    // Start's fixed place, moved only by a start section too wide for the room before it.
    const std::optional<float> pinned = !isVertical && startIsFixed(instance)
        ? std::optional<float>(std::max(instance.fixedStart, contentMainStart + instance.startSection->width()))
        : std::nullopt;
    const float centerSlotMain =
        std::min(pinned ? std::max(0.0F, contentMainEnd - *pinned) : contentMainSpan, centerNaturalMain);
    const float centerSlotStart =
        pinned.value_or(contentMainStart + std::max(0.0F, (contentMainSpan - centerSlotMain) * 0.5F));
    // Offset of the section origin within its slot along the main axis.
    const float centerSectionOffset = pinned
        ? 0.0F
        : (centerSlotMain - (isVertical ? instance.centerSection->height() : instance.centerSection->width())) * 0.5F + clockShift;
    const float centerSlotEnd = centerSlotStart + centerSlotMain;
    float startSlotMain;
    float endSlotMain;
    if (!instance.centerWidgets.empty()) {
      startSlotMain = std::max(0.0F, centerSlotStart - contentMainStart);
      endSlotMain = std::max(0.0F, contentMainEnd - centerSlotEnd);
      if (instance.barConfig.islands && centerNaturalMain < 1.0F) {
        // Nothing of the bar's own stands in the middle: a long end side passes it whole, and the clock steps aside.
        const float natural = isVertical ? instance.endSection->height() : instance.endSection->width();
        endSlotMain = std::max(endSlotMain, std::min(natural, contentMainSpan));
      }
      configureSlot(instance.startSlot, contentMainStart, startSlotMain);
      configureSlot(instance.centerSlot, centerSlotStart, centerSlotMain);
      configureSlot(instance.endSlot, contentMainEnd - endSlotMain, endSlotMain);
    } else {
      // Allow start/end sections to take the full width if center is empty
      const float startNaturalMain = isVertical ? instance.startSection->height() : instance.startSection->width();
      const float endNaturalMain = isVertical ? instance.endSection->height() : instance.endSection->width();

      // Prioritize end section, because control center is likely to be there, and we don't
      // want it to be clipped by a super long start section, so the user loses access to settings.
      endSlotMain = std::min(endNaturalMain, contentMainSpan);
      startSlotMain = std::min(startNaturalMain, contentMainSpan - endSlotMain);
      configureSlot(instance.startSlot, contentMainStart, startSlotMain);
      configureSlot(instance.centerSlot, contentMainStart + startSlotMain, 0.0F);
      configureSlot(instance.endSlot, contentMainEnd - endSlotMain, endSlotMain);
    }

    if (isVertical) {
      instance.startSection->setPosition((slotCross - instance.startSection->width()) * 0.5F, 0.0F);
      instance.centerSection->setPosition((slotCross - instance.centerSection->width()) * 0.5F, centerSectionOffset);
      instance.endSection->setPosition(
          (slotCross - instance.endSection->width()) * 0.5F, endSlotMain - instance.endSection->height()
      );
    } else {
      instance.startSection->setPosition(0.0F, (slotCross - instance.startSection->height()) * 0.5F);
      instance.centerSection->setPosition(centerSectionOffset, (slotCross - instance.centerSection->height()) * 0.5F);
      instance.endSection->setPosition(
          endSlotMain - instance.endSection->width(), (slotCross - instance.endSection->height()) * 0.5F
      );
    }

    // Along the bar the gaps between the widgets set their hit targets; inside a widget only its layout moves them.
    const auto applyHitTargets = [&](Node* section, const Node* slot, const auto& widgets) {
      if (contentLaidOut) {
        applyBarWidgetHitTargets(section, slot, isVertical);
        return;
      }
      for (const auto& widget : widgets) {
        for (Node* node : {widget->layoutBoundsNode(), widget->outerNode(), widget->root()}) {
          applyBarNodeHitTarget(node, slot, isVertical);
        }
      }
    };
    applyHitTargets(instance.startSection, instance.startSlot, instance.startWidgets);
    applyHitTargets(instance.centerSection, instance.centerSlot, instance.centerWidgets);
    applyHitTargets(instance.endSection, instance.endSlot, instance.endWidgets);
    extendCapsuleHitTargets(instance.startCapsuleRuns, isVertical, Tokens::componentIslandInsetSymbol);
    extendCapsuleHitTargets(instance.centerCapsuleRuns, isVertical, Tokens::componentIslandInsetSymbol);
    extendCapsuleHitTargets(instance.endCapsuleRuns, isVertical, Tokens::componentIslandInsetSymbol);

    // Ghost pills for capsule-less widgets: positioned on the bar-level underlay with the
    // metrics an enabled capsule would have (capsuleCross across the bar, capsule padding
    // along it). Runs after sections are positioned so absolute coordinates are final; the
    // widget's hit target is widened to match the pill.
    if (instance.hoverUnderlay != nullptr) {
      // In an island the hover pill is concentric with it (R7): the island height minus the cell inset on each side.
      const float hoverCross = instance.barConfig.islands
          ? std::max(1.0F, capsuleCross - 2.0F * std::round(Tokens::componentIslandCellInset * instance.barConfig.scale))
          : capsuleCross;
      float underlayX = 0.0F;
      float underlayY = 0.0F;
      Node::absolutePosition(instance.hoverUnderlay, underlayX, underlayY);
      auto placeGhostPills = [&](std::vector<std::unique_ptr<Widget>>& widgets) {
        for (auto& widget : widgets) {
          Box* box = widget->barHoverBox();
          Node* root = widget->outerNode();
          if (box == nullptr || root == nullptr || widget->barCapsuleShell() != nullptr) {
            continue;
          }
          if (!root->visible() || !root->participatesInLayout()) {
            box->setSize(0.0F, 0.0F);
            continue;
          }
          float rootX = 0.0F;
          float rootY = 0.0F;
          // From the centre, which a press scale leaves in place.
          Node::mapToScene(root, root->width() * 0.5F, root->height() * 0.5F, rootX, rootY);
          rootX -= underlayX + root->width() * 0.5F;
          rootY -= underlayY + root->height() * 0.5F;
          const float mainExtent = isVertical ? root->height() : root->width();
          const float pad = mainExtent > 0.5F ? widget->barCapsuleSpec().padding * widget->contentScale() : 0.0F;
          const float hoverW = isVertical ? hoverCross : root->width() + 2.0F * pad;
          const float hoverH = isVertical ? root->height() + 2.0F * pad : hoverCross;
          box->setPosition(
              isVertical ? rootX + (root->width() - hoverCross) * 0.5F : rootX - pad,
              isVertical ? rootY - pad : rootY + (root->height() - hoverCross) * 0.5F
          );
          box->setSize(hoverW, hoverH);
          box->setRadius(widget->resolvedBarCapsuleRadius(hoverW, hoverH));
          if (auto* area = dynamic_cast<InputArea*>(root)) {
            auto outset = area->hitTestOutset();
            if (isVertical) {
              outset.top += pad;
              outset.bottom += pad;
            } else {
              outset.left += pad;
              outset.right += pad;
            }
            area->setHitTestOutset(outset);
          }
        }
      };
      placeGhostPills(instance.startWidgets);
      placeGhostPills(instance.centerWidgets);
      placeGhostPills(instance.endWidgets);

      auto placeGroupHoverPills = [&](std::vector<BarCapsuleRun>& runs) {
        for (auto& run : runs) {
          if (run.container == nullptr || run.shell == nullptr) {
            continue;
          }
          float shellX = 0.0F;
          float shellY = 0.0F;
          Node::absolutePosition(run.shell, shellX, shellY);
          shellX -= underlayX;
          shellY -= underlayY;
          const float shellMainStart = isVertical ? shellY : shellX;
          const Widget* radiusSource = !run.widgets.empty() ? run.widgets.front() : nullptr;
          for (Widget* widget : run.widgets) {
            Node* root = widget != nullptr ? widget->outerNode() : nullptr;
            Box* box = widget != nullptr ? widget->barHoverBox() : nullptr;
            if (box != nullptr
                && (root == nullptr || !root->visible() || !root->participatesInLayout() || !root->hitTestVisible())) {
              box->setSize(0.0F, 0.0F);
            }
          }

          const auto laidOut = capsuleMemberSlices(run, isVertical, Tokens::componentIslandInsetSymbol);
          for (const auto& member : laidOut) {
            Widget* widget = run.widgets[member.widgetIndex];
            Box* box = widget->barHoverBox();
            if (box == nullptr) {
              continue;
            }

            const float rootX = shellX + member.x;
            const float rootY = shellY + member.y;
            // hover_as_one: every member's pill spans the whole group, so the hovered one lights all of it.
            const bool asOne = run.spec.hoverAsOne;
            const float mainStart = shellMainStart + (asOne ? laidOut.front().sliceStart : member.sliceStart);
            const float mainEnd = shellMainStart + (asOne ? laidOut.back().sliceEnd : member.sliceEnd);
            const float mainExtent = std::max(0.0F, mainEnd - mainStart);
            const float hoverW = isVertical ? hoverCross : mainExtent;
            const float hoverH = isVertical ? mainExtent : hoverCross;
            box->setPosition(
                isVertical ? rootX + (member.width - hoverCross) * 0.5F : mainStart,
                isVertical ? mainStart : rootY + (member.height - hoverCross) * 0.5F
            );
            box->setSize(hoverW, hoverH);
            box->setRadius(
                radiusSource != nullptr ? radiusSource->resolvedBarCapsuleRadius(hoverW, hoverH)
                                        : widget->resolvedBarCapsuleRadius(hoverW, hoverH)
            );
          }
        }
      };
      placeGroupHoverPills(instance.startCapsuleRuns);
      placeGroupHoverPills(instance.centerCapsuleRuns);
      placeGroupHoverPills(instance.endCapsuleRuns);
    }
    if (screenEdgeClick) {
      auto extendHitTestOutsetToScreenEdge = [&](Node* node, bool start) {
        if (node == nullptr) {
          return;
        }
        auto hitTestOutset = node->hitTestOutset();
        if (start) {
          if (isVertical) {
            hitTestOutset.top += paddingInsideSection;
          } else {
            hitTestOutset.left += paddingInsideSection;
          }
        } else {
          if (isVertical) {
            hitTestOutset.bottom += paddingInsideSectionEnd;
          } else {
            hitTestOutset.right += paddingInsideSectionEnd;
          }
        }
        node->setHitTestOutset(hitTestOutset);
      };
      if (!instance.startWidgets.empty()) {
        auto* widget = instance.startWidgets.front().get();
        extendHitTestOutsetToScreenEdge(widget->outerNode(), true);
        extendHitTestOutsetToScreenEdge(widget->root(), true);
      }
      if (!instance.endWidgets.empty()) {
        auto* widget = instance.endWidgets.back().get();
        extendHitTestOutsetToScreenEdge(widget->outerNode(), false);
        extendHitTestOutsetToScreenEdge(widget->root(), false);
      }
    }
    layoutBarIslands(instance, isVertical);
    for (const auto* widgets : {&instance.startWidgets, &instance.centerWidgets, &instance.endWidgets}) {
      for (const auto& widget : *widgets) {
        widget->placed();
      }
    }
  }


} // namespace

void Bar::buildScene(BarInstance& instance, std::uint32_t width, std::uint32_t height) {
  uiAssertNotRendering("Bar::buildScene");
  if (m_renderContext == nullptr || instance.surface == nullptr) {
    return;
  }
  Renderer& renderer = instance.surface->renderTarget().renderer();

  const auto w = static_cast<float>(width);
  const auto h = static_cast<float>(height);
  const float padding = barMainPadding(instance.barConfig);
  const auto widgetSpacing = static_cast<float>(instance.barConfig.widgetSpacing);
  const auto& shadowConfig = shadowSettings(m_config->config());
  const auto shadowOffset = shadowDirectionOffset(shadowConfig.direction);
  const float shadowSize = ui::surface_shadow::enabled(instance.barConfig.shadow, shadowConfig)
      ? static_cast<float>(ui::surface_shadow::blurRadius())
      : 0.0F;
  const auto shadowOffsetX = static_cast<float>(shadowOffset.x);
  const auto shadowOffsetY = static_cast<float>(shadowOffset.y);
  const bool isBottom = instance.barConfig.position == "bottom";
  const bool isRight = instance.barConfig.position == "right";
  const bool isVertical = (instance.barConfig.position == "left" || instance.barConfig.position == "right");
  const auto concave = barConcaveShape(instance.barConfig);

  const float innerSurfaceExtension = barInnerSurfaceExtension(instance.barConfig, shadowConfig, w, h);
  const auto barVisual = computeBarVisualGeometry(instance.barConfig, shadowConfig, w, h, innerSurfaceExtension);
  const float barAreaX = barVisual.x;
  const float barAreaY = barVisual.y;
  const float barAreaW = barVisual.width;
  const float barAreaH = barVisual.height;

  const bool created = instance.sceneRoot == nullptr;
  if (created) {
    instance.sceneRoot = ui::node({});
    instance.sceneRoot->setAnimationManager(&instance.animations);
    instance.sceneRoot->setSize(w, h);

    auto slide = ui::node({});
    slide->setParticipatesInLayout(false);
    instance.slideRoot = instance.sceneRoot->addChild(std::move(slide));

    instance.scrim = static_cast<Box*>(instance.slideRoot->addChild(ui::box()));
    instance.scrim->setHitTestVisible(false);
    instance.frost = static_cast<Box*>(instance.slideRoot->addChild(ui::box({.visible = false})));
    instance.frost->setHitTestVisible(false);
    // Bar background
    instance.bg = static_cast<Box*>(instance.slideRoot->addChild(ui::box()));
    instance.edgeLine = static_cast<Box*>(instance.slideRoot->addChild(ui::box()));
    instance.edgeLine->setHitTestVisible(false);
    for (std::size_t i = 0; i < instance.islands.size(); ++i) {
      if (shadowSize > 0.0F) {
        auto shadow = ui::box();
        shadow->setHitTestVisible(false);
        shadow->setZIndex(-1);
        shadow->setVisible(false);
        instance.islandShadows[i] = static_cast<Box*>(instance.slideRoot->addChild(std::move(shadow)));
      }
      Box*& island = instance.islands[i];
      island = static_cast<Box*>(instance.slideRoot->addChild(ui::box()));
      island->setHitTestVisible(false);
      island->setVisible(instance.barConfig.islands);
    }

    // Shadow — bar shape copy rendered with large SDF softness to simulate a blurred drop shadow.
    if (shadowSize > 0.0F) {
      instance.shadow = static_cast<Box*>(instance.slideRoot->addChild(
          ui::box({
              .configure = [](Box& shadow) { shadow.setHitTestVisible(false); },
          })
      ));

      auto leftClip = ui::node({});
      leftClip->setClipChildren(true);
      leftClip->setZIndex(-1);
      instance.shadowLeftClip = instance.slideRoot->addChild(std::move(leftClip));
      instance.shadowLeft = static_cast<Box*>(instance.shadowLeftClip->addChild(ui::box()));

      auto rightClip = ui::node({});
      rightClip->setClipChildren(true);
      rightClip->setZIndex(-1);
      instance.shadowRightClip = instance.slideRoot->addChild(std::move(rightClip));
      instance.shadowRight = static_cast<Box*>(instance.shadowRightClip->addChild(ui::box()));
    }
    // Note: shadow is inserted before bar sections so it renders below them (z=-1 is set below).

    auto contentClip = ui::node({});
    contentClip->setClipChildren(true);
    instance.contentClip = instance.slideRoot->addChild(std::move(contentClip));

    auto hoverUnderlay = ui::node({});
    hoverUnderlay->setHitTestVisible(false);
    hoverUnderlay->setSize(static_cast<float>(w), static_cast<float>(h));
    instance.hoverUnderlay = instance.slideRoot->addChild(std::move(hoverUnderlay));

    auto makeSlot = [&instance] {
      auto slot = ui::node({});
      slot->setClipChildren(true);
      return instance.contentClip->addChild(std::move(slot));
    };
    instance.startSlot = makeSlot();
    instance.centerSlot = makeSlot();
    instance.endSlot = makeSlot();

    // Create section boxes
    auto makeSection = [widgetSpacing, isVertical] {
      auto section = ui::flex(
          isVertical ? FlexDirection::Vertical : FlexDirection::Horizontal,
          {
              .align = FlexAlign::Center,
              .gap = widgetSpacing,
          }
      );
      section->setMirrorInRtl(false);
      return section;
    };

    instance.startSection = static_cast<Flex*>(instance.startSlot->addChild(makeSection()));
    instance.centerSection = static_cast<Flex*>(instance.centerSlot->addChild(makeSection()));
    instance.endSection = static_cast<Flex*>(instance.endSlot->addChild(makeSection()));

    attachWidgetsToSections(instance);

    // Wire up InputDispatcher for this instance
    instance.inputDispatcher.setSceneRoot(instance.sceneRoot.get());
    instance.inputDispatcher.setCursorShapeCallback([this](std::uint32_t serial, CursorShape shape) {
      m_platform->setCursorShape(serial, std::to_underlying(shape));
    });
    instance.inputDispatcher.setHoverChangeCallback([this, inst = &instance](InputArea* /*old*/, InputArea* next) {
      if (next != nullptr) {
        next->setTooltipPlacement(tooltipPlacementAwayFromEdge(inst->barConfig.position));
      }
      TooltipManager::instance().onBarHoverChange(
          tooltipAreaForHover(*inst, next), inst->surface.get(), m_platform->wayland().outputId(inst->output)
      );
      updateWidgetHoverHighlight(*inst, next);
      updateAccordionExpansion(*inst, next);
    });
    instance.inputDispatcher.setPressChangeCallback(
        [this, inst = &instance](InputArea& area, std::uint32_t button, bool pressed) {
          // The release of any button ends the hold, so it ends the press too.
          if (button == BTN_LEFT || !pressed) {
            animateAreaPress(*inst, area, pressed);
          }
        }
    );

    // A new surface starts with no compositor translate: the shell places the content again.
    instance.compositorSlide = false;
    instance.compositorSliding = false;
    if (barConfigUsesSlideSurface(instance.barConfig)) {
      instance.slideRoot->setOpacity(1.0F);
    } else {
      instance.slideRoot->setOpacity(1.0F);
      instance.hideOpacity = 1.0F;
    }

    instance.surface->setSceneRoot(instance.sceneRoot.get());
  }

  ensureExtraIslands(instance, shadowSize > 0.0F);

  // Update root size on reconfigure
  instance.sceneRoot->setSize(w, h);
  if (instance.slideRoot != nullptr) {
    instance.slideRoot->setSize(w, h);
  }
  if (instance.hoverUnderlay != nullptr) {
    instance.hoverUnderlay->setSize(w, h);
  }

  // Background covers only the bar visual area (not the shadow extension).
  // Keep it exactly aligned with the shadow shape; the shadow shader now
  // draws only outside the rect, so any size mismatch is visible at corners.
  if (instance.bg != nullptr) {
    // In islands mode the island pills carry the material; the bar body stays unpainted.
    const bool paintBody = !instance.barConfig.islands;
    const RoundedRectStyle bgStyle{
        .fill = paintBody ? colorForRole(materialRole(), barBodyTint(instance.barConfig), instance.sceneRoot.get())
                          : rgba(0.0F, 0.0F, 0.0F, 0.0F),
        .border = resolveColorSpec(colorSpecFromRole(ColorRole::Stroke), instance.sceneRoot.get()),
        .fillMode = FillMode::Solid,
        .corners = concave.corners,
        .logicalInset = concave.logicalInset,
        .radius = concave.radii,
        .softness = 0.0F,
        .borderWidth = paintBody ? instance.barConfig.borderWidth : 0.0F,
    };
    instance.bg->setStyle(bgStyle);
    // (barAreaX/Y/W/H) is the body; the shader expands outward by logicalInset into
    // the visual rect, so the node must be sized to the visual rect.
    instance.bg->setPosition(barAreaX - concave.logicalInset.left, barAreaY - concave.logicalInset.top);
    instance.bg->setSize(
        barAreaW + concave.logicalInset.left + concave.logicalInset.right,
        barAreaH + concave.logicalInset.top + concave.logicalInset.bottom
    );
  }
  if (instance.scrim != nullptr) {
    applyBackdropInk(instance);
  }
  if (instance.frost != nullptr) {
    instance.frost->setPosition(barAreaX, barAreaY);
    instance.frost->setSize(barAreaW, barAreaH);
    syncFrost(instance); // the scrim under the text counts, and where the text is depends on the size
  }
  if (instance.edgeLine != nullptr) {
    const std::string& position = instance.barConfig.position;
    // A bare bar (no body, macOS layout) has no edge to mark.
    const bool flush = !instance.barConfig.islands && instance.barConfig.marginEdge == 0 && !barIsBare(instance.barConfig);
    instance.edgeLine->setVisible(flush);
    instance.edgeLine->setFill(colorSpecFromRole(ColorRole::Stroke));
    const float line = 1.0F;
    if (position == "bottom" || position == "top") {
      instance.edgeLine->setSize(barAreaW, line);
      instance.edgeLine->setPosition(barAreaX, position == "bottom" ? barAreaY : barAreaY + barAreaH - line);
    } else {
      instance.edgeLine->setSize(line, barAreaH);
      instance.edgeLine->setPosition(position == "right" ? barAreaX : barAreaX + barAreaW - line, barAreaY);
    }
  }

  instance.paletteConn = paletteChanged().connect([this, inst = &instance] {
    applyBackgroundPalette(*inst);
    if (inst->surface != nullptr) {
      inst->surface->requestRedraw();
    }
  });
  // A glass change (Reduce Transparency among them) resets the root to the island tone; the palette pass puts a bare
  // bar's backdrop ink back, or leaves the island tone when the bar now paints its solid body.
  instance.glassConn = bindIslandTone(instance.sceneRoot, [this, inst = &instance] {
    applyBackgroundPalette(*inst);
    applyBarCompositorBlur(*inst);
    if (inst->surface != nullptr) {
      inst->surface->requestRedraw();
    }
  });
  applyBackgroundPalette(instance);
  if (instance.contentClip != nullptr) {
    instance.contentClip->setPosition(barAreaX, barAreaY);
    instance.contentClip->setSize(barAreaW, barAreaH);
    const float room = dockIconRoom(instance.barConfig, isVertical);
    instance.contentClip->setClipOutset(room, 0.0F, 0.0F, room);
  }

  applyBarShadowStyle(instance, shadowConfig, w, h);

  layoutBarSections(instance, renderer, barAreaW, barAreaH, padding, isVertical, BarPass::Layout);
  notifyCenterIslandSpace(instance);

  float contentLeft = barAreaX;
  float contentTop = barAreaY;
  float contentRight = barAreaX + barAreaW;
  float contentBottom = barAreaY + barAreaH;
  if (instance.shadow != nullptr) {
    const float sx = barAreaX + shadowOffsetX;
    const float sy = barAreaY + shadowOffsetY;
    contentLeft = std::min(contentLeft, sx);
    contentTop = std::min(contentTop, sy);
    contentRight = std::max(contentRight, sx + barAreaW);
    contentBottom = std::max(contentBottom, sy + barAreaH);
  }
  // Concave spikes extend past the body on the inner edge; include them so the bar
  // slides fully off-screen when hidden.
  contentLeft -= concave.logicalInset.left;
  contentTop -= concave.logicalInset.top;
  contentRight += concave.logicalInset.right;
  contentBottom += concave.logicalInset.bottom;
  const auto hiddenDelta = computeAutoHideHiddenDelta(
      isVertical, isBottom, isRight, w, h, contentLeft, contentTop, contentRight, contentBottom
  );
  instance.slideHiddenDx = hiddenDelta.first;
  instance.slideHiddenDy = hiddenDelta.second;
  if (!barHidesByIsland(instance.barConfig)) {
    instance.pieces[0].rest = {barAreaX, barAreaY, barAreaW, barAreaH};
  }
  if (created && barConfigUsesSlideSurface(instance.barConfig)) {
    placeHidingPieces(instance);
  }
  if (barHidesByIsland(instance.barConfig)) {
    layoutBarIslands(instance, isVertical);
  }
  syncBarSlideLayerTransform(instance);

  syncBarAutoHideInputRegion(instance);
  syncBarSurfaceChrome(instance);  syncSheetTracker(instance);
}

void Bar::refreshWindowState() {
  for (auto& inst : m_instances) {
    if (inst->surface == nullptr) {
      continue;
    }
    bool any = false;
    for (const auto* lane : {&inst->startWidgets, &inst->centerWidgets, &inst->endWidgets}) {
      for (const auto& widget : *lane) {
        if (dynamic_cast<ActiveWindowWidget*>(widget.get()) != nullptr
            || dynamic_cast<WorkspacesWidget*>(widget.get()) != nullptr
            || dynamic_cast<TaskbarWidget*>(widget.get()) != nullptr
            || dynamic_cast<WindowMenuWidget*>(widget.get()) != nullptr) {
          widget->markBarUpdateDirty();
          any = true;
        }
      }
    }
    if (any) {
      inst->surface->requestUpdateOnly();
      if (inst->animations.hasActive() || instanceNeedsFrameTick(*inst)) {
        inst->surface->requestRedraw();
      }
    }
  }
}

void Bar::updateWidgets(BarInstance& instance, bool fullLayout) {
  if (m_renderContext == nullptr || instance.surface == nullptr) {
    return;
  }
  Renderer& renderer = instance.surface->renderTarget().renderer();

  const auto w = static_cast<float>(instance.surface->width());
  const auto h = static_cast<float>(instance.surface->height());
  const float padding = barMainPadding(instance.barConfig);
  const bool isVertical = (instance.barConfig.position == "left" || instance.barConfig.position == "right");
  const auto& shadowConfig = shadowSettings(m_config->config());
  const float innerSurfaceExtension = barInnerSurfaceExtension(instance.barConfig, shadowConfig, w, h);
  const auto barVisual = computeBarVisualGeometry(instance.barConfig, shadowConfig, w, h, innerSurfaceExtension);
  const float barAreaW = barVisual.width;
  const float barAreaH = barVisual.height;

  const bool full = fullLayout || std::exchange(instance.allWidgetsDirty, false);
  auto updateSection = [&](std::vector<std::unique_ptr<Widget>>& widgets) {
    const auto* menu = widgets.size() > 1 ? dynamic_cast<WindowMenuWidget*>(widgets[1].get()) : nullptr;
    const bool menuDirty = menu != nullptr && (full || menu->barUpdateDirty());
    for (auto& widget : widgets) {
      if (widget->root() == nullptr) {
        continue;
      }
      const bool isAnchor = (widget == widgets.front() && menu != nullptr);
      const bool dirty = full || widget->consumeBarUpdateDirty() || (isAnchor && menuDirty);
      if (!dirty) {
        continue;
      }
      if (isAnchor && menu->holdsAnchor()) {
        continue;
      }
      widget->update(renderer);
      widget->markBarLayoutDirty();
    }
    if (menu != nullptr && menuDirty && !menu->holdsAnchor() && widgets.front()->root() != nullptr
        && !widgets.front()->barLayoutDirty()) {
      widgets.front()->update(renderer);
      widgets.front()->markBarLayoutDirty();
    }
  };

  updateSection(instance.startWidgets);
  updateSection(instance.centerWidgets);
  updateSection(instance.endWidgets);
  layoutBarSections(
      instance, renderer, barAreaW, barAreaH, padding, isVertical, full ? BarPass::Layout : BarPass::DirtyWidgets
  );
  notifyCenterIslandSpace(instance);
  applyBarCompositorBlur(instance);
  syncSheetTracker(instance);
}

void Bar::prepareFrame(BarInstance& instance, bool needsUpdate, bool needsLayout) {
  if (m_renderContext == nullptr || instance.surface == nullptr) {
    return;
  }

  Renderer& renderer = instance.surface->renderTarget().renderer();

  if (needsUpdate) {
    m_renderContext->makeCurrent(instance.surface->renderTarget());
    UiPhaseScope updatePhase(UiPhase::Update);
    updateWidgets(instance, needsLayout);
    if (instance.widgetsNew) {
      syncFocusRows(instance);
      instance.widgetsNew = false;
    }
    return;
  }

  if (needsLayout) {
    m_renderContext->makeCurrent(instance.surface->renderTarget());
  }

  const auto w = static_cast<float>(instance.surface->width());
  const auto h = static_cast<float>(instance.surface->height());
  const float padding = barMainPadding(instance.barConfig);
  const bool isVertical = (instance.barConfig.position == "left" || instance.barConfig.position == "right");
  const auto& shadowConfig = shadowSettings(m_config->config());
  const float innerSurfaceExtension = barInnerSurfaceExtension(instance.barConfig, shadowConfig, w, h);
  const auto barVisual = computeBarVisualGeometry(instance.barConfig, shadowConfig, w, h, innerSurfaceExtension);
  const float barAreaW = barVisual.width;
  const float barAreaH = barVisual.height;

  {
    UiPhaseScope layoutPhase(UiPhase::Layout);
    layoutBarSections(
        instance, renderer, barAreaW, barAreaH, padding, isVertical, needsLayout ? BarPass::Layout : BarPass::Placement
    );
    notifyCenterIslandSpace(instance);
  }
  applyBarCompositorBlur(instance);
  syncSheetTracker(instance);
  if (needsLayout) {
    syncFocusRows(instance);
  }
}

