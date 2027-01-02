#include "compositors/compositor_platform.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "core/log.h"
#include "core/process/process.h"
#include "core/scoped_timer.h"
#include "core/timer_manager.h"
#include "core/ui_phase.h"
#include "idle/idle_inhibitor.h"
#include "ipc/ipc_arg_parse.h"
#include "ipc/ipc_service.h"
#include "render/animation/motion_service.h"
#include "render/render_context.h"
#include "render/scene/input_area.h"
#include "shell/bar/bar.h"
#include "bar/bar_corner_shape.h"
#include "shell/bar/bar_internal.h"
#include "shell/chrome_edges.h"
#include "bar/bar_reserved_zone.h"
#include "shell/bar/widget.h"
#include "shell/bar/widget_gesture_defaults.h"
#include "shell/bar/widgets/plugin_widget.h"
#include "shell/bar/widgets/spacer_widget.h"
#include "shell/bar/widgets/taskbar_widget.h"
#include "shell/bar/widgets/tray_widget.h"
#include "shell/panel/panel_manager.h"
#include "shell/tooltip/tooltip_manager.h"
#include "ui/builders.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "ui/surface_shadow.h"
#include "util/string_utils.h"
#include "wayland/dsk_surface_client.h"
#include "wayland/wayland_connection.h"
#include "tokens/island.h"
#include "tokens/island_center.h"
#include "tokens/sheet.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <linux/input-event-codes.h>
#include <optional>
#include <ranges>
#include <unordered_set>
#include <wayland-client-core.h>
#include <wayland-client-protocol.h>

using namespace bar_detail;

namespace {

  constexpr Logger kLog("bar");

} // namespace

namespace bar_detail {

  std::pair<float, float> surfaceOriginForOutputLocal(const BarInstance& instance, const WaylandOutput& outputInfo) {
    if (instance.surface == nullptr) {
      return {0.0F, 0.0F};
    }
    const auto* surface = instance.surface.get();
    const std::uint32_t anchor = surface->anchor();
    const bool aTop = (anchor & LayerShellAnchor::Top) != 0;
    const bool aBottom = (anchor & LayerShellAnchor::Bottom) != 0;
    const bool aLeft = (anchor & LayerShellAnchor::Left) != 0;
    const bool aRight = (anchor & LayerShellAnchor::Right) != 0;
    const auto mTop = static_cast<float>(surface->marginTop());
    const auto mRight = static_cast<float>(surface->marginRight());
    const auto mBottom = static_cast<float>(surface->marginBottom());
    const auto mLeft = static_cast<float>(surface->marginLeft());
    const auto surfW = static_cast<float>(surface->width());
    const auto surfH = static_cast<float>(surface->height());
    const auto outputW = static_cast<float>(outputInfo.effectiveLogicalWidth());
    const auto outputH = static_cast<float>(outputInfo.effectiveLogicalHeight());

    float x = mLeft;
    float y = mTop;
    if (aRight && !aLeft) {
      x = std::max(0.0F, outputW - mRight - surfW);
    }

    if (aBottom && !aTop) {
      y = std::max(0.0F, outputH - mBottom - surfH);
    }
    return {x, y};
  }


} // namespace

namespace {

  bool isBarDeadZone(const BarInstance& instance, float sceneX, float sceneY) {
    if (widgetAtPoint(instance, sceneX, sceneY) != nullptr) {
      return false;
    }
    return pointInsideNode(instance.startSection, sceneX, sceneY)
        || pointInsideNode(instance.centerSection, sceneX, sceneY)
        || pointInsideNode(instance.endSection, sceneX, sceneY)
        || pointInsideNode(instance.sceneRoot.get(), sceneX, sceneY);
  }


} // namespace

namespace bar_detail {

  // Bar tooltips stay suppressed while any panel opened from the bar is alive.
  void suppressTooltipForOpenPanel(std::string_view panelId) {
    TooltipManager::instance().suppressBarTooltipsForPanel(panelId);
  }

  // The visible island under bar-surface point sx, sy, as x, y, width, height in the bar surface.
  std::optional<std::array<float, 4>> islandRectAt(const BarInstance& instance, float sx, float sy, const Box* only) {
    if (!instance.barConfig.islands) {
      return std::nullopt;
    }
    for (std::size_t i = 0; i < instance.islandCount(); ++i) {
      const Box* island = instance.islandBox(i);
      if (island == nullptr || !island->visible() || (only != nullptr && island != only)) {
        continue;
      }
      float x = island->x();
      float y = island->y();
      if (island->parent() != nullptr) {
        Node::mapToScene(island->parent(), island->x(), island->y(), x, y);
      }
      const float w = island->width();
      const float h = island->height();
      if (sx >= x && sx < x + w && sy >= y && sy < y + h) {
        return std::array<float, 4>{x, y, w, h};
      }
    }
    return std::nullopt;
  }

  std::optional<std::size_t> islandLaneAt(const BarInstance& instance, float sx, float sy) {
    for (std::size_t i = 0; i < instance.islandCount(); ++i) {
      if (islandRectAt(instance, sx, sy, instance.islandBox(i)).has_value()) {
        return instance.islandLane(i);
      }
    }
    return std::nullopt;
  }

} // namespace

namespace {

  // The dead zone has no widget to anchor to, so a panel action anchors at the pointer instead.
  void openPanelAtBarPointer(
      BarInstance& instance, float sx, float sy, CompositorPlatform* platform, std::string_view sourceBarName,
      std::string_view panelId, std::string_view context, bool toggle
  ) {
    auto& panelManager = PanelManager::instance();
    if (toggle && panelManager.isOpenPanel(panelId) && !panelManager.targetsAnotherOutput(panelId, instance.output)) {
      panelManager.closePanel();
      return;
    }

    float anchorX = sx;
    float anchorY = sy;
    if (platform != nullptr && instance.output != nullptr) {
      if (const auto* out = platform->findOutputByWl(instance.output); out != nullptr && out->hasUsableGeometry()) {
        const auto [surfaceX, surfaceY] = surfaceOriginForOutputLocal(instance, *out);
        anchorX += surfaceX;
        anchorY += surfaceY;
      }
    }
    panelManager.openPanel(
        std::string(panelId),
        PanelOpenRequest{
            .output = instance.output,
            .anchorX = anchorX,
            .anchorY = anchorY,
            .hasAnchorPosition = true,
            .context = context,
            .sourceBarName = sourceBarName,
            .userInput = true,
        }
    );
  }

  bool dispatchBarDeadZoneGesture(
      BarInstance& instance, noctalia::bar::Gesture gesture, float sx, float sy, CompositorPlatform* platform,
      const noctalia::bar::WidgetActionDispatcher& dispatcher
  ) {
    const auto* action = instance.deadZoneBindings.find(gesture);
    if (action == nullptr) {
      return false;
    }

    if (action->kind == noctalia::bar::WidgetAction::Kind::Ipc && noctalia::bar::isAnchoredPanelVerb(action->verb)) {
      const auto args = noctalia::bar::parsePanelVerbArgs(action->args);
      if (args.panelId.empty()) {
        kLog.error(
            "bar.{}.dead_zone.{}: \"{}\" needs a panel id", instance.barConfig.name, gestureConfigKey(gesture),
            action->verb
        );
        return false;
      }
      openPanelAtBarPointer(
          instance, sx, sy, platform, instance.barConfig.name, args.panelId, args.panelContext,
          action->verb == "panel-toggle"
      );
      return true;
    }

    // The dispatcher reports the command and the failure itself; repeating it here would double
    // every line on a held scroll.
    return dispatcher.run(*action, IpcInvocationContext{.barName = instance.barConfig.name, .output = instance.output});
  }

  bool handleBarDeadZoneButton(
      BarInstance& instance, float sx, float sy, std::uint32_t button, CompositorPlatform* platform,
      const noctalia::bar::WidgetActionDispatcher& dispatcher
  ) {
    if (!isBarDeadZone(instance, sx, sy)) {
      return false;
    }
    const auto gesture = noctalia::bar::gestureForButton(button);
    if (!gesture.has_value()) {
      return false;
    }
    return dispatchBarDeadZoneGesture(instance, *gesture, sx, sy, platform, dispatcher);
  }

  bool handleBarDeadZoneAxis(
      BarInstance& instance, float sx, float sy, const PointerEvent& event, CompositorPlatform* platform,
      const noctalia::bar::WidgetActionDispatcher& dispatcher
  ) {
    if (!isBarDeadZone(instance, sx, sy)) {
      return false;
    }

    // Routed through a scene-less InputArea for detent accumulation. Cycle actions fire once per
    // gesture; other actions fire for every step, matching a widget's scroll bindings.
    instance.deadZoneAxisSink.setOnAxisHandler([&](const InputArea::PointerData& data) {
      const auto gesture = noctalia::bar::gestureForScroll(data.axis, data.scrollSteps());
      if (!gesture.has_value()) {
        return false;
      }
      const auto* action = instance.deadZoneBindings.find(*gesture);
      if (!data.scrollStepStartsGesture() && action != nullptr && dispatcher.cycles(*action)) {
        return true;
      }
      return dispatchBarDeadZoneGesture(instance, *gesture, sx, sy, platform, dispatcher);
    });
    return instance.deadZoneAxisSink.dispatchAxis(
        sx, sy, event.axis, event.axisSource, event.axisValue, event.axisDiscrete, event.axisValue120, event.axisLines,
        event.axisGestureSerial
    );
  }


  // Island content inset from its pill edge. The bar's main-axis padding equals it, so the pill's outer edge sits at the
  // bar's end margin.
  struct IslandInsets {
    float start;
    float end;
  };

  IslandInsets barIslandInsets(const BarConfig& config, std::size_t island) {
    const float inset = std::round(Tokens::componentIslandEndInset * config.scale);
    const bool vertical = config.position == "left" || config.position == "right";
    // A vertical left island ends at the app icon, whose 16 box carries about 2 of clear margin.
    return {inset, island == 0 && vertical ? std::round((Tokens::componentIslandEndInset - 2.0F) * config.scale) : inset};
  }


} // namespace

namespace bar_detail {

  float barMainPadding(const BarConfig& config) {
    return config.islands ? barIslandInsets(config, 0).start : static_cast<float>(config.padding);
  }

  float barMainPaddingEnd(const BarConfig& config) {
    return config.islands ? barIslandInsets(config, 2).end
                          : static_cast<float>(config.paddingEnd >= 0 ? config.paddingEnd : config.padding);
  }

  const std::vector<std::unique_ptr<Widget>>& barLaneWidgets(const BarInstance& instance, std::size_t lane) {
    switch (lane) {
    case 0: return instance.startWidgets;
    case 1: return instance.centerWidgets;
    default: return instance.endWidgets;
    }
  }

  namespace {

    SpacerWidget* islandBreakOf(const std::unique_ptr<Widget>& widget) {
      auto* spacer = dynamic_cast<SpacerWidget*>(widget.get());
      return spacer != nullptr && spacer->isIslandBreak() ? spacer : nullptr;
    }

    // What stands at the ends of the widgets [first, last) of a lane. A whole island's widget holds the inset itself, so
    // the island ends where it does; any other widget has the island's inset past it.
    struct IslandEnds {
      bool content = false;
      bool wholeStart = false;
      bool wholeEnd = false;
      bool vacant = true;
      Widget::IslandSwell swell;
    };

    IslandEnds islandEnds(const std::vector<std::unique_ptr<Widget>>& widgets, std::size_t first, std::size_t last) {
      IslandEnds ends;
      for (std::size_t i = first; i < last; ++i) {
        const Widget& widget = *widgets[i];
        if (dynamic_cast<const SpacerWidget*>(&widget) != nullptr || widget.root() == nullptr || !widget.root()->visible()) {
          continue;
        }
        ends.wholeStart = ends.content ? ends.wholeStart : widget.isWholeIsland();
        ends.wholeEnd = widget.isWholeIsland();
        ends.swell.start = ends.content ? ends.swell.start : widget.islandSwell().start;
        ends.swell.end = widget.islandSwell().end;
        ends.vacant = ends.vacant && widget.vacant();
        ends.content = true;
      }
      return ends;
    }

    IslandInsets islandInsets(const IslandEnds& ends, const IslandInsets& inset) {
      return {ends.wholeStart ? 0.0F : inset.start, ends.wholeEnd ? 0.0F : inset.end};
    }

    // Two neighbouring islands of one lane sit islandGap apart: the break spans the gap and both facing insets.
    float barIslandBreakExtent(BarInstance& instance, std::size_t lane, const SpacerWidget& spacer, const IslandEnds& before, const IslandEnds& after) {
      const BarConfig& config = instance.barConfig;
      const IslandInsets inset = barIslandInsets(config, lane);
      const float facingBefore = before.content ? islandInsets(before, inset).end : 0.0F;
      const float facingAfter = after.content ? islandInsets(after, inset).start : 0.0F;
      if (spacer.keepsClockRoom()) {
        // The islands on both sides of the clock stand islandGap from it.
        const float rest = instance.clockWidth > 0.0F ? instance.clockWidth : Tokens::componentIslandCenterRestWidth * config.scale;
        const float clock = instance.clockDrawn > 0.0F ? instance.clockDrawn : rest;
        const float gaps = 2.0F * Tokens::componentIslandGap * config.scale;
        const float room = std::round(clock + gaps);
        instance.clockGrown = room - std::round(rest + gaps);
        instance.clockMiddle = facingBefore + room * 0.5F;
        return facingBefore + room + facingAfter;
      }
      return std::round(Tokens::componentIslandGap * config.scale) + facingBefore + facingAfter;
    }

  } // namespace

  std::vector<BarLaneSegment> barLaneSegments(const BarInstance& instance, std::size_t lane) {
    const auto& widgets = barLaneWidgets(instance, lane);
    std::vector<BarLaneSegment> segments;
    std::size_t first = 0;
    for (std::size_t i = 0; i < widgets.size(); ++i) {
      if (islandBreakOf(widgets[i]) != nullptr && widgets[i]->root() != nullptr && widgets[i]->root()->visible()) {
        segments.push_back({first, i});
        first = i + 1;
      }
    }
    segments.push_back({first, widgets.size()});
    return segments;
  }

  BarLaneOverhang barLaneOverhang(const BarInstance& instance, std::size_t lane) {
    if (!instance.barConfig.islands) {
      return {};
    }
    const auto ends = islandEnds(barLaneWidgets(instance, lane), 0, barLaneWidgets(instance, lane).size());
    if (!ends.content) {
      return {};
    }
    const IslandInsets inset = islandInsets(ends, barIslandInsets(instance.barConfig, lane));
    return {inset.start, inset.end};
  }

  void resolveIslandBreaks(BarInstance& instance, Renderer& renderer, float areaW, float areaH) {
    for (std::size_t lane = 0; lane < 3; ++lane) {
      const auto& widgets = barLaneWidgets(instance, lane);
      std::vector<SpacerWidget*> breaks;
      // ends[k]: of the widgets between break k - 1 (or the lane start) and break k (or the lane end).
      std::vector<IslandEnds> ends;
      std::size_t first = 0;
      for (std::size_t i = 0; i < widgets.size(); ++i) {
        if (auto* spacer = islandBreakOf(widgets[i]); spacer != nullptr) {
          breaks.push_back(spacer);
          ends.push_back(islandEnds(widgets, first, i));
          first = i + 1;
        }
      }
      ends.push_back(islandEnds(widgets, first, widgets.size()));
      for (std::size_t k = 0; k < breaks.size(); ++k) {
        // The clock is there whatever stands beside it, so one pill is enough to need its room.
        const bool beside = breaks[k]->keepsClockRoom() ? ends[k].content || ends[k + 1].content
                                                        : ends[k].content && ends[k + 1].content;
        const bool active = instance.barConfig.islands && beside;
        const float extent = active ? barIslandBreakExtent(instance, lane, *breaks[k], ends[k], ends[k + 1]) : 0.0F;
        if (breaks[k]->setBreakExtent(extent)) {
          breaks[k]->layout(renderer, areaW, areaH);
        }
      }
    }
  }

  void ensureExtraIslands(BarInstance& instance, bool withShadows) {
    if (instance.slideRoot == nullptr || !instance.barConfig.islands) {
      return;
    }
    std::size_t needed = 0;
    for (std::size_t lane = 0; lane < 3; ++lane) {
      for (const auto& widget : barLaneWidgets(instance, lane)) {
        needed += islandBreakOf(widget) != nullptr ? 1 : 0;
      }
    }
    // Islands paint under the content: they go in before the content clip, as the three lane islands do.
    const auto insertIsland = [&instance](std::unique_ptr<Node> node) {
      const auto& children = instance.slideRoot->children();
      const auto it = std::ranges::find_if(children, [&](const auto& child) { return child.get() == instance.contentClip; });
      return instance.contentClip != nullptr
          ? instance.slideRoot->insertChildAt(static_cast<std::size_t>(it - children.begin()), std::move(node))
          : instance.slideRoot->addChild(std::move(node));
    };
    while (instance.extraIslands.size() < needed) {
      BarInstance::ExtraIsland extra;
      if (withShadows) {
        auto shadow = ui::box();
        shadow->setHitTestVisible(false);
        shadow->setZIndex(-1);
        shadow->setVisible(false);
        extra.shadow = static_cast<Box*>(insertIsland(std::move(shadow)));
      }
      auto island = ui::box();
      island->setHitTestVisible(false);
      island->setVisible(false);
      extra.island = static_cast<Box*>(insertIsland(std::move(island)));
      instance.extraIslands.push_back(extra);
    }
  }

  // An island fades with its content: a widget alone on it takes its island along when it comes or goes.
  float contentOpacity(const std::vector<std::unique_ptr<Widget>>& widgets, const BarLaneSegment& segment) {
    std::optional<float> opacity;
    for (std::size_t i = segment.first; i < std::min(segment.last, widgets.size()); ++i) {
      const Widget& widget = *widgets[i];
      const Node* root = widget.root();
      if (dynamic_cast<const SpacerWidget*>(&widget) == nullptr && root != nullptr && root->visible()) {
        opacity = std::max(opacity.value_or(0.0F), widget.layoutBoundsNode()->opacity());
      }
    }
    return opacity.value_or(1.0F);
  }

  // Each island spans the bar's thickness and its widgets' extent plus an inset of 0.3 x thickness at both ends. A lane
  // with a shown island_break has one island per segment; the last one is islands[lane].
  // The live activity rests in the center of a bar with no center widgets; about its resting length.
  constexpr float kLiveActivityExtent = 200.0F;

  void layoutBarIslands(BarInstance& instance, bool isVertical) {
    if (!instance.barConfig.islands || instance.bg == nullptr || instance.slideRoot == nullptr) {
      return;
    }
    float rootX = 0.0F;
    float rootY = 0.0F;
    Node::absolutePosition(instance.slideRoot, rootX, rootY);
    const float cross = isVertical ? instance.bg->width() : instance.bg->height();
    const bool byIsland = barHidesByIsland(instance.barConfig);
    const std::array<Node*, 3> slots{instance.startSlot, instance.centerSlot, instance.endSlot};
    instance.contentClip->setClipChildren(!byIsland);
    float slideX = 0.0F;
    float slideY = 0.0F;
    const auto place = [&](Box* island, Box* shadow, bool shown, float opacity, float mainStart, float mainEnd,
                           const IslandInsets& inset) {
      if (island == nullptr) {
        return;
      }
      island->setVisible(shown);
      island->setOpacity(opacity);
      if (shadow != nullptr) {
        shadow->setOpacity(opacity);
      }
      if (shadow != nullptr) {
        // With dsk shapes the compositor draws each island's shadow from its elevation.
        shadow->setVisible(shown && instance.islandShapes.empty());
      }
      if (!shown) {
        return;
      }
      const float main = mainEnd - mainStart;
      const float w = isVertical ? cross : main + inset.start + inset.end;
      const float h = isVertical ? main + inset.start + inset.end : cross;
      island->setPosition(
          isVertical ? instance.bg->x() + slideX : mainStart - rootX - inset.start,
          isVertical ? mainStart - rootY - inset.start : instance.bg->y() + slideY
      );
      island->setSize(w, h);
      island->setRadius(Style::pillRadius(w, h));
      if (shadow != nullptr && instance.islandShadowStyle.has_value()) {
        // One setStyle with the final radius: a style-then-radius pair marks the shadow dirty on every bar update.
        RoundedRectStyle shadowStyle = *instance.islandShadowStyle;
        shadowStyle.radius = Style::pillRadius(w, h);
        shadow->setStyle(shadowStyle);
        // The style cuts the island out at +offset, so the shadow node sits at the island + offset (as the dock).
        const ShadowDirectionOffset offset = instance.islandShadowOffset;
        shadow->setPosition(island->x() + static_cast<float>(offset.x), island->y() + static_cast<float>(offset.y));
        shadow->setSize(w, h);
      }
    };
    for (auto& extra : instance.extraIslands) {
      extra.lane = BarInstance::ExtraIsland::kUnassigned;
    }
    std::size_t nextExtra = 0;
    const std::array<Flex*, 3> sections{instance.startSection, instance.centerSection, instance.endSection};
    for (std::size_t lane = 0; lane < sections.size(); ++lane) {
      const Flex* section = sections[lane];
      const float main = section == nullptr ? 0.0F : (isVertical ? section->height() : section->width());
      const bool shown = section != nullptr && section->visible() && main > 0.5F;
      float x = 0.0F;
      float y = 0.0F;
      if (section != nullptr) {
        Node::absolutePosition(section, x, y);
      }
      const float sectionStart = isVertical ? y : x;
      const float sectionEnd = sectionStart + main;
      const IslandInsets inset = barIslandInsets(instance.barConfig, lane);
      const MotionService::Reveal pose =
          byIsland ? MotionService::instance().reveal(instance.pieces[lane].shown) : MotionService::Reveal{};
      if (slots[lane] != nullptr) {
        slots[lane]->setOpacity(pose.opacity);
      }
      if (byIsland) {
        auto& piece = instance.pieces[lane];
        slideX = instance.slideHiddenDx * pose.away;
        slideY = instance.slideHiddenDy * pose.away;
        slots[lane]->setPosition(isVertical ? slideX : slots[lane]->x(), isVertical ? slots[lane]->y() : slideY);
        float restStart = sectionStart - inset.start;
        float restMain = shown ? main + inset.start + inset.end : 0.0F;
        if (lane == 1 && instance.centerWidgets.empty()) {
          restMain = kLiveActivityExtent * instance.barConfig.scale;
          restStart = isVertical ? rootY + instance.bg->y() + (instance.bg->height() - restMain) * 0.5F
                                 : rootX + instance.bg->x() + (instance.bg->width() - restMain) * 0.5F;
        }
        piece.rest = isVertical ? shell::ChromeRect{rootX + instance.bg->x(), restStart, cross, restMain}
                                : shell::ChromeRect{restStart, rootY + instance.bg->y(), restMain, cross};
      }
      const auto& widgets = barLaneWidgets(instance, lane);
      const auto segments = shown ? barLaneSegments(instance, lane) : std::vector<BarLaneSegment>(1);
      float segmentStart = sectionStart;
      for (std::size_t j = 0; j < segments.size(); ++j) {
        const bool last = j + 1 == segments.size();
        float segmentEnd = sectionEnd;
        float nextStart = sectionEnd;
        if (!last) {
          const Node* breakNode = widgets[segments[j].last]->layoutBoundsNode();
          float bx = 0.0F;
          float by = 0.0F;
          Node::absolutePosition(breakNode, bx, by);
          segmentEnd = isVertical ? by : bx;
          nextStart = segmentEnd + (isVertical ? breakNode->height() : breakNode->width());
        }
        Box* island = nullptr;
        Box* shadow = nullptr;
        if (last) {
          island = instance.islands[lane];
          shadow = instance.islandShadows[lane];
        } else if (nextExtra < instance.extraIslands.size()) {
          auto& extra = instance.extraIslands[nextExtra++];
          extra.lane = lane;
          island = extra.island;
          shadow = extra.shadow;
        }
        const IslandEnds ends = islandEnds(widgets, segments[j].first, std::min(segments[j].last, widgets.size()));
        place(
            island, shadow, shown && segmentEnd - segmentStart > 0.5F && !(ends.content && ends.vacant),
            pose.opacity * contentOpacity(widgets, segments[j]), segmentStart - ends.swell.start,
            segmentEnd + ends.swell.end, islandInsets(ends, inset)
        );
        segmentStart = nextStart;
      }
    }
    for (std::size_t k = nextExtra; k < instance.extraIslands.size(); ++k) {
      place(instance.extraIslands[k].island, instance.extraIslands[k].shadow, false, 1.0F, 0.0F, 0.0F, IslandInsets{});
    }
  }

} // namespace

void Bar::syncSheetTracker(BarInstance& instance) {
  dsk_surface_manager_v1* manager = m_platform != nullptr ? m_platform->wayland().dskSurfaceManager() : nullptr;
  Box* island = instance.islands[2];
  if (manager == nullptr
      || instance.surface == nullptr
      || instance.surface->wlSurface() == nullptr
      || !instance.barConfig.islands
      || instance.barConfig.position != "top"
      || island == nullptr
      || !island->visible()) {
    instance.sheetTracker.reset();
    return;
  }
  float x = 0.0F;
  float y = 0.0F;
  Node::absolutePosition(island, x, y);
  const std::array<float, 4> rect{x, y, island->width(), island->height()};
  if (instance.sheetTracker != nullptr && rect == instance.sheetTrackerRect) {
    return;
  }
  if (instance.sheetTracker == nullptr) {
    BarInstance* inst = &instance;
    instance.sheetTracker = std::make_shared<DskTrackerClient>(
        manager, instance.surface->wlSurface(),
        DskTrackerClient::Callbacks{
            .interacting = [this, inst] { openSheetFromTracker(*inst); },
            .idle = [this, inst](double position) { finishSheetTracker(*inst, position); },
        }
    );
    instance.sheetTracker->setRange(0.0, Tokens::componentSheetOpenDrag);
    instance.sheetTracker->addSnap(0.0);
    instance.sheetTracker->addSnap(Tokens::componentSheetOpenDrag);
  }
  wl_region* region = wl_compositor_create_region(m_platform->wayland().compositor());
  wl_region_add(
      region, static_cast<std::int32_t>(std::lround(x)), static_cast<std::int32_t>(std::lround(y)),
      static_cast<std::int32_t>(std::lround(rect[2])), static_cast<std::int32_t>(std::lround(rect[3]))
  );
  instance.sheetTracker->setSource(DskTrackerClient::Axis::Vertical, 0, region);
  wl_region_destroy(region);
  instance.sheetTrackerRect = rect;
  // Tracker state applies on the bar surface's next commit.
  instance.surface->requestRedraw();
}

void Bar::openSheetFromTracker(BarInstance& instance) {
  constexpr std::string_view kPanel = "control-center";
  if (PanelManager::instance().isOpenPanel(kPanel) || instance.sheetTracker == nullptr) {
    return;
  }
  const auto& r = instance.sheetTrackerRect;
  float anchorX = r[0] + r[2] * 0.5F;
  float anchorY = r[1] + r[3] * 0.5F;
  std::optional<std::array<float, 4>> onOutput;
  if (m_platform != nullptr && instance.output != nullptr) {
    if (const auto* out = m_platform->findOutputByWl(instance.output); out != nullptr && out->hasUsableGeometry()) {
      const auto [surfaceX, surfaceY] = surfaceOriginForOutputLocal(instance, *out);
      anchorX += surfaceX;
      anchorY += surfaceY;
      onOutput = std::array<float, 4>{r[0] + surfaceX, r[1] + surfaceY, r[2], r[3]};
    }
  }
  std::weak_ptr<DskTrackerClient> tracker = instance.sheetTracker;
  BarInstance* inst = &instance;
  PanelManager::instance().openPanel(
      std::string(kPanel),
      PanelOpenRequest{
          .output = instance.output,
          .anchorX = anchorX,
          .anchorY = anchorY,
          .hasAnchorPosition = true,
          .context = "quick",
          .sourceBarName = instance.barConfig.name,
          .sourceSurface = instance.surface->wlSurface(),
          .sourceRect = r,
          .sourceOutputRect = onOutput,
          .tracker = tracker,
          .trackerRange = Tokens::componentSheetOpenDrag,
          // The tracker lives on this bar's surface, so the tracker being alive means `inst` is too.
          .commitTracker =
              [tracker, inst] {
                if (!tracker.expired() && inst->surface != nullptr) {
                  inst->surface->requestRedraw();
                }
              },
      }
  );
}

void Bar::finishSheetTracker(BarInstance& instance, double position) {
  auto& panels = PanelManager::instance();
  const bool open = position >= Tokens::componentSheetOpenDrag * 0.5;
  // A cancelled drag on another output must leave the original sheet intact.
  if (panels.targetsAnotherOutput("control-center", instance.output)) {
    if (open) {
      panels.openPanel(
          "control-center", {.output = instance.output, .context = "quick", .sourceBarName = instance.barConfig.name}
      );
    }
  } else {
    panels.finishTrackerOpen(open);
  }
  // A tracker keeps its bindings; a new one starts the next drag clean. Not from inside its own callback.
  std::weak_ptr<DskTrackerClient> tracker = instance.sheetTracker;
  BarInstance* inst = &instance;
  DeferredCall::callLater([tracker, inst] {
    if (tracker.expired()) {
      return;
    }
    inst->sheetTracker.reset();
    if (inst->surface != nullptr) {
      inst->surface->requestRedraw();
    }
  });
}

void Bar::tellPointer(const BarInstance& instance, shell::BarPointer event) const {
  const auto* output = m_platform != nullptr ? m_platform->findOutputByWl(instance.output) : nullptr;
  if (!m_pointerCallback || output == nullptr || instance.surface == nullptr) {
    return;
  }
  const auto [x, y] = surfaceOriginForOutputLocal(instance, *output);
  const DockEdge edge = shell::edgeOf(instance.barConfig);
  const bool vertical = edge == DockEdge::Left || edge == DockEdge::Right;
  m_pointerCallback({
      .event = event,
      .surface = instance.surface->wlSurface(),
      .output = instance.output,
      .edge = edge,
      .along = vertical ? y + instance.lastPointerSy : x + instance.lastPointerSx,
  });
}

bool Bar::onPointerEvent(const PointerEvent& event) {
  bool consumed = false;
  BarInstance* targetInstance = nullptr;
  if (event.surface != nullptr) {
    targetInstance = instanceForSurface(event.surface);
  } else {
    targetInstance = m_hoveredInstance;
  }

  auto routeWidgetPopups = [&](BarInstance& instance) {
    auto routeGroup = [&](std::vector<std::unique_ptr<Widget>>& widgets) {
      for (auto& widget : widgets) {
        if (widget != nullptr && widget->onPointerEvent(event)) {
          return true;
        }
      }
      return false;
    };
    return routeGroup(instance.startWidgets) || routeGroup(instance.centerWidgets) || routeGroup(instance.endWidgets);
  };
  if (targetInstance != nullptr) {
    if (!instanceAcceptsPointerInput(*targetInstance)) {
      clearInstancePointerState(*targetInstance);
      return false;
    }
    if (routeWidgetPopups(*targetInstance)) {
      return true;
    }
  } else {
    for (const auto& instance : m_instances) {
      if (instance != nullptr && instanceAcceptsPointerInput(*instance) && routeWidgetPopups(*instance)) {
        return true;
      }
    }
  }

  if (targetInstance != nullptr && targetInstance->attachedPopupCount > 0) {
    switch (event.type) {
    case PointerEvent::Type::Enter:
      m_hoveredInstance = targetInstance;
      targetInstance->pointerInside = true;
      break;
    case PointerEvent::Type::Leave:
      targetInstance->pointerInside = false;
      if (m_hoveredInstance == targetInstance) {
        m_hoveredInstance = nullptr;
      }
      break;
    case PointerEvent::Type::Motion:
    case PointerEvent::Type::Button:
    case PointerEvent::Type::Axis:
      if (event.type == PointerEvent::Type::Button && event.button == BTN_RIGHT && event.pressed) {
        const auto sx = static_cast<float>(event.sx);
        const auto sy = static_cast<float>(event.sy);
        if (!handleBarDeadZoneButton(*targetInstance, sx, sy, event.button, m_platform, m_actionDispatcher)) {
          openPanelAtBarPointer(
              *targetInstance, sx, sy, m_platform, targetInstance->barConfig.name, "control-center", "quick", true
          );
        }
        return true;
      }
      break;
    }
    return false;
  }

  switch (event.type) {
  case PointerEvent::Type::Enter: {
    auto it = m_surfaceMap.find(event.surface);
    if (it == m_surfaceMap.end()) {
      break;
    }
    m_hoveredInstance = it->second;
    BarInstance* const entered = m_hoveredInstance;
    entered->lastPointerSx = static_cast<float>(event.sx);
    entered->lastPointerSy = static_cast<float>(event.sy);
    entered->pointerInside = true;
    const auto [sx, sy] = pointAtRest(*entered, entered->lastPointerSx, entered->lastPointerSy);
    entered->inputDispatcher.pointerEnter(sx, sy, event.serial);
    // pointerEnter can re-enter the Wayland event loop (tooltip popup work),
    // which may clear or change m_hoveredInstance before we dereference it.
    if (m_hoveredInstance != entered) {
      break;
    }
    if (barSupportsSlideBehavior(m_hoveredInstance->barConfig) && m_hoveredInstance->sceneRoot != nullptr) {
      updateHiding(*m_hoveredInstance);
    }
    tellPointer(*entered, shell::BarPointer::Enter);
    break;
  }
  case PointerEvent::Type::Leave: {
    if (m_hoveredInstance != nullptr) {
      tellPointer(*m_hoveredInstance, shell::BarPointer::Leave);
      m_hoveredInstance->pointerInside = false;
      m_hoveredInstance->inputDispatcher.pointerLeave();
      updateAccordionExpansion(*m_hoveredInstance, nullptr);
      scheduleHiding();
      m_hoveredInstance = nullptr;
    }
    break;
  }
  case PointerEvent::Type::Motion: {
    if (m_hoveredInstance == nullptr)
      break;
    BarInstance* const hovered = m_hoveredInstance;
    hovered->lastPointerSx = static_cast<float>(event.sx);
    hovered->lastPointerSy = static_cast<float>(event.sy);
    tellPointer(*hovered, shell::BarPointer::Move);
    const auto [sx, sy] = pointAtRest(*hovered, hovered->lastPointerSx, hovered->lastPointerSy);
    hovered->inputDispatcher.pointerMotion(sx, sy, 0);
    // pointerMotion can re-enter the Wayland event loop (tooltip popup work),
    // which may clear or change m_hoveredInstance before we dereference it.
    if (m_hoveredInstance != hovered) {
      break;
    }
    updateAccordionExpansion(*hovered, hovered->inputDispatcher.hoveredArea());
    if (barHidesByIsland(hovered->barConfig)) {
      updateHiding(*hovered);
    }
    break;
  }
  case PointerEvent::Type::Button: {
    if (m_hoveredInstance == nullptr)
      break;
    BarInstance* const hovered = m_hoveredInstance;
    hovered->lastPointerSx = static_cast<float>(event.sx);
    hovered->lastPointerSy = static_cast<float>(event.sy);
    const auto [sx, sy] = pointAtRest(*hovered, hovered->lastPointerSx, hovered->lastPointerSy);
    const bool pressed = event.pressed;
    if (pressed) {
      tellPointer(*hovered, shell::BarPointer::Press);
    }
    consumed = hovered->inputDispatcher.pointerButton(sx, sy, event.button, pressed, event.serial, event.time, event.touch);
    // Opening a widget's panel can change which bar is under the pointer during dispatch.
    if (m_hoveredInstance != hovered) {
      break;
    }
    if (pressed
        && !consumed
        && handleBarDeadZoneButton(*hovered, sx, sy, event.button, m_platform, m_actionDispatcher)) {
      consumed = true;
    }

    break;
  }
  case PointerEvent::Type::Axis: {
    if (m_hoveredInstance == nullptr)
      break;
    m_hoveredInstance->lastPointerSx = static_cast<float>(event.sx);
    m_hoveredInstance->lastPointerSy = static_cast<float>(event.sy);
    const auto [sx, sy] =
        pointAtRest(*m_hoveredInstance, m_hoveredInstance->lastPointerSx, m_hoveredInstance->lastPointerSy);
    const bool axisConsumed = m_hoveredInstance->inputDispatcher.pointerAxis(
        sx, sy, event.axis, event.axisSource, event.axisValue, event.axisDiscrete, event.axisValue120, event.axisLines,
        event.axisGestureSerial
    );
    if (!axisConsumed) {
      handleBarDeadZoneAxis(*m_hoveredInstance, sx, sy, event, m_platform, m_actionDispatcher);
    }
    break;
  }
  }

  // Trigger redraw if any widget changed visual state
  if (m_hoveredInstance != nullptr
      && m_hoveredInstance->sceneRoot != nullptr
      && (m_hoveredInstance->sceneRoot->paintDirty() || m_hoveredInstance->sceneRoot->layoutDirty())) {
    if (m_hoveredInstance->sceneRoot->layoutDirty()) {
      m_hoveredInstance->surface->requestLayout();
    } else {
      m_hoveredInstance->surface->requestRedraw();
    }
  }

  return consumed;
}

