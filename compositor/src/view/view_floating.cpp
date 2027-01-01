#include "layout/layout_settings.h"
#include "layout/scrolling.h"
#include "model/model_context.h"
#include "model/pointer_port.h"
#include "model/xwayland_port.h"
#include "output/output.h"
#include "output/screens.h"
#include "scene/effect_registry.h"
#include "scene/surface_blur.h"
#include "settings/appearance_settings.h"
#include "view/view.h"
extern "C" {
#include <andromedafx/render/effect.h>
}
#include "view/size_hints.h"
#include "view/view_internal.h"
#include "view/windows.h"
// clang-format off
#include <algorithm>
#include <ranges>
#include <utility>
#include "wlr.h"
// clang-format on
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"

namespace andromeda {
  wlr_box View::floatingUsableArea() const { return homeArea(true); }

  wlr_box View::maximizedUsableArea() const { return homeArea(false); }

  const Output* View::homeOutput() const {
    const Output* home = nullptr;
    if (m_workspace != nullptr && m_workspace->group() != nullptr) {
      home = m_workspace->group()->output();
    }
    if (home == nullptr && m_model.windows.scratchpads() != nullptr) {
      home = m_model.windows.scratchpads()->outputFor(this);
    }
    return home;
  }

  KeyboardRoom View::homeKeyboard() const {
    const Output* home = homeOutput();
    return home != nullptr ? home->keyboardRoom() : KeyboardRoom();
  }

  wlr_box View::homeArea(bool floats) const {
    const Output* home = homeOutput();
    if (home == nullptr) {
      return m_model.screens.usableAreaAt(layoutX(), layoutY(), floats);
    }
    return floats ? home->floatingArea() : home->usableArea();
  }

  wlr_box View::floatingMarginArea(const wlr_box& usable, const ResolvedLayoutConfig* layout) const {
    if (layout == nullptr && m_workspace != nullptr) {
      layout = &m_workspace->layoutConfig();
    }
    const LayoutStruts& struts = layout != nullptr ? layout->struts : layoutSettings().struts;
    const int pad = layout != nullptr ? layout->edgePad : layoutEdgePad(appearanceSettings(), layoutSettings().gap);
    const wlr_box inside = applyLayoutStruts(usable, struts);
    const wlr_box inset{
        .x = inside.x + pad,
        .y = inside.y + pad,
        .width = inside.width - (2 * pad),
        .height = inside.height - (2 * pad),
    };
    return inset.width > 0 && inset.height > 0 ? inset : usable;
  }

  wlr_box View::floatingMaximizedBox(
      const wlr_box& usable, const ResolvedLayoutConfig* layout, std::optional<int> titleBar
  ) const {
    if (usable.width <= 0 || usable.height <= 0) {
      return usable;
    }
    const wlr_box area = contentBoxInTile(
        maximizedToEdges() ? usable : floatingMarginArea(usable, layout), titleBar.value_or(titleBarHeight())
    );
    // A client whose maximum size is below the area (a fixed-size splash) keeps that size, centered in the area
    // rather than pinned to its corner.
    const SizeHints hints = sizeHints();
    const int width = std::min(area.width, clampWidth(area.width, hints));
    const int height = std::min(area.height, clampHeight(area.height, hints));
    return {
        .x = area.x + ((area.width - width) / 2),
        .y = area.y + ((area.height - height) / 2),
        .width = width,
        .height = height,
    };
  }

  wlr_box View::openingUsableArea(Output* targetOutput, bool floats) const {
    const PointerPosition pointer = m_model.ports.pointer->position().value_or(PointerPosition{});
    if (targetOutput == nullptr) {
      return m_model.screens.usableAreaAt(pointer.x, pointer.y, floats);
    }
    wlr_box usable = floats ? targetOutput->floatingArea() : targetOutput->usableArea();
    if (usable.width <= 0 || usable.height <= 0) {
      wlr_output_layout_get_box(m_model.screens.layout(), targetOutput->wlr(), &usable);
    }
    if (usable.width <= 0 || usable.height <= 0) {
      usable = m_model.screens.usableAreaAt(pointer.x, pointer.y, floats);
    }
    return usable;
  }

  FloatingPoint View::grabbableOrigin(FloatingPoint origin, const wlr_box& usable) const {
    return keepTitleBarReachable(clampFloatingOrigin(origin, committedContentBox(), usable), titleBarHeight(), usable);
  }

  FloatingPoint View::settleFloatingDrop(int x, int y) {
    const wlr_box usable = floatingUsableArea();
    const FloatingPoint settled = grabbableOrigin({x, y}, usable);
    // A drop in the middle of a size change moves with the size: the drop point is where the window will rest.
    if (settled.x != x || settled.y != y || sizeAnimating()) {
      animateTo(settled.x, settled.y);
    } else {
      setPosition(x, y);
    }
    rememberFloatingPosition();
    return settled;
  }

  std::optional<FloatingPoint> View::floatingClampTarget(FloatingPoint origin, int width, int height, bool resize) {
    if (tiled() || !mapped() || attached() || scheduledFullscreen() || scheduledMaximized() || sizeGrabActive()) {
      return std::nullopt;
    }
    if (m_model.ports.pointer->isDraggingView(this)) {
      return std::nullopt;
    }
    const wlr_box usable = floatingUsableArea();
    if (usable.width <= 0 || usable.height <= 0 || width <= 0 || height <= 0) {
      return std::nullopt;
    }
    const wlr_box& geo = committedContentBox();
    const wlr_box box{.x = geo.x, .y = geo.y, .width = width, .height = height};
    const FloatingPoint clamped = keepTitleBarReachable(
        resize ? clampFloatingOriginForResize(origin, box, usable) : clampFloatingOrigin(origin, box, usable),
        titleBarHeight(), usable
    );
    if (clamped.x == origin.x && clamped.y == origin.y) {
      return std::nullopt;
    }
    return clamped;
  }

  void View::clampFloatingPosition() {
    // Mid-tween the clamp applies to where the tween is headed and retargets it. Skipping instead would spend the
    // usable-change check on a target that settles out of the margin, and the change is never re-checked.
    const bool animating = m_posX.animating() || m_posY.animating();
    const wlr_box& geo = committedContentBox();
    const FloatingPoint origin{
        .x = animating ? layoutTargetX() : layoutX(),
        .y = animating ? layoutTargetY() : layoutY(),
    };
    if (const auto clamped = floatingClampTarget(origin, geo.width, geo.height, false)) {
      if (animating) {
        animateTo(clamped->x, clamped->y);
      } else {
        setPosition(clamped->x, clamped->y);
      }
    }
  }

  void View::clampFloatingPositionForSize(int width, int height) {
    const FloatingPoint origin{.x = layoutTargetX(), .y = layoutTargetY()};
    if (const auto clamped = floatingClampTarget(origin, width, height, true)) {
      animateTo(clamped->x, clamped->y);
    }
  }

  void View::keepGrownFloatInside(const ClientSize& before, const ClientSize& after, bool animate) {
    const wlr_box usable = floatingUsableArea();
    if (attached()
        || snapSpot()
        || sizeGrabActive()
        || m_model.ports.pointer->isDraggingView(this)
        || before.width <= 0
        || before.height <= 0
        || usable.width <= 0
        || usable.height <= 0) {
      return;
    }
    const FloatingPoint origin{.x = layoutTargetX(), .y = layoutTargetY()};
    const FloatingPoint kept = floatingOriginAfterGrowth(
        origin, {before.width, before.height}, {after.width, after.height}, titleBarHeight(), usable
    );
    if (kept.x == origin.x && kept.y == origin.y) {
      return;
    }
    if (animate || m_posX.animating() || m_posY.animating()) {
      animateTo(kept.x, kept.y);
    } else {
      setPosition(kept.x, kept.y);
    }
    rememberFloatingPosition();
  }

  void View::rememberFloatingPosition() {
    if (tiled()) {
      return;
    }
    m_floating.rememberPositionFraction({layoutTargetX(), layoutTargetY()}, floatingUsableArea());
  }

  void View::restoreFloatingPosition(bool rememberRestored) {
    if (tiled()) {
      return;
    }
    const wlr_box usable = floatingUsableArea();
    if (const std::optional<FloatingPoint> restored = m_floating.restoredOrigin(usable)) {
      // The remembered fraction is proportional, so on a smaller output it can resolve outside the grabbable margin
      // (a scale jump can leave the window fully off). Placements land inside it, and the clamped origin (where the
      // window actually is) is what gets re-anchored.
      const FloatingPoint origin = grabbableOrigin(*restored, usable);
      animateTo(origin.x, origin.y);
      if (rememberRestored) {
        // Re-anchor on the new usable area so a second deliberate cross-output move lands proportionally again.
        m_floating.rememberPositionFraction(origin, usable);
      }
      return;
    }
    clampFloatingPosition();
  }

  bool View::centerFloating() {
    if (!mapped() || tiled() || scheduledFullscreen() || currentFullscreen()) {
      return false;
    }
    const wlr_box usable = floatingUsableArea();
    const wlr_box& geo = committedContentBox();
    if (usable.width <= 0 || usable.height <= 0 || geo.width <= 0 || geo.height <= 0) {
      return false;
    }
    FloatingPoint origin = centeredOrigin(usable, geo.width, geo.height + titleBarHeight());
    origin.y += titleBarHeight();
    clearSnapState();
    animateTo(origin.x, origin.y);
    m_floating.rememberPositionFraction(origin, usable);
    return true;
  }

  bool View::moveFloatingTo(const WindowPosition& position) {
    if (!mapped() || tiled() || scheduledFullscreen() || currentFullscreen()) {
      return false;
    }

    const wlr_box usable = floatingUsableArea();

    const auto floatingPosition = getFloatingPosition(usable, position, std::nullopt);
    if (!floatingPosition) {
      return false;
    }
    clearSnapState();
    animateTo(floatingPosition->x, floatingPosition->y);
    m_floating.rememberPositionFraction(*floatingPosition, usable);
    return true;
  }

  bool View::moveFloatingBy(int deltaX, int deltaY) {
    if (!mapped() || tiled() || scheduledFullscreen() || currentFullscreen()) {
      return false;
    }
    const wlr_box& geo = committedContentBox();
    const wlr_box usable = floatingUsableArea();
    if (usable.width <= 0 || usable.height <= 0 || geo.width <= 0 || geo.height <= 0) {
      return false;
    }
    FloatingPoint origin = {.x = layoutTargetX() + deltaX, .y = layoutTargetY() + deltaY};
    origin = clampFloatingOrigin(origin, geo, usable);
    clearSnapState();
    animateTo(origin.x, origin.y);
    m_floating.rememberPositionFraction(origin, usable);
    return true;
  }

  bool View::moveFloatingToEdge(wlr_edges edge) {
    if (!mapped() || tiled() || scheduledFullscreen() || currentFullscreen()) {
      return false;
    }
    const wlr_box& geo = committedContentBox();
    const wlr_box usable = floatingUsableArea();
    if (usable.width <= 0 || usable.height <= 0 || geo.width <= 0 || geo.height <= 0) {
      return false;
    }
    const wlr_box area = floatingMarginArea(usable);
    const FloatingPoint current{.x = layoutTargetX(), .y = layoutTargetY()};
    FloatingPoint origin = current;
    switch (edge) {
    case WLR_EDGE_LEFT:
      origin.x = area.x;
      break;
    case WLR_EDGE_RIGHT:
      origin.x = area.x + area.width - geo.width;
      break;
    case WLR_EDGE_TOP:
      origin.y = area.y;
      break;
    case WLR_EDGE_BOTTOM:
      origin.y = area.y + area.height - geo.height;
      break;
    case WLR_EDGE_NONE:
      return false;
    }
    if (origin.x == current.x && origin.y == current.y) {
      return false;
    }
    clearSnapState();
    animateTo(origin.x, origin.y);
    m_floating.rememberPositionFraction(origin, usable);
    return true;
  }

  std::optional<wlr_box> View::defaultFloatingBox() {
    const wlr_box usable = floatingUsableArea();
    const SizeHints hints = sizeHints();
    auto [width, height] = ruleFloatingSize(m_opening.rule(), usable);
    if (width <= 0) {
      width = clampWidth(usable.width * 2 / 3, hints);
    }
    if (height <= 0) {
      height = clampHeight(usable.height * 2 / 3, hints);
    }
    const auto origin = getFloatingPosition(usable, m_opening.rule().defaultPosition, std::array{width, height});
    if (!origin) {
      return std::nullopt;
    }
    return wlr_box{.x = origin->x, .y = origin->y, .width = width, .height = height};
  }

  std::optional<FloatingPoint> View::getFloatingPosition(
      const wlr_box usable, const std::optional<WindowPosition>& position, const std::optional<std::array<int, 2>> size
  ) {
    if (usable.width <= 0 || usable.height <= 0) {
      return std::nullopt;
    }

    int w;
    int h;
    // Use size if provided
    if (size) {
      w = (*size)[0];
      h = (*size)[1];
    } else {
      const wlr_box& geo = committedContentBox();
      w = geo.width > 0 ? geo.width : usable.width;
      h = geo.height > 0 ? geo.height : usable.height;
    }
    // Floats keep their own size; only center within the usable area.
    const int width = w;
    const int height = h;
    FloatingPoint origin = centeredOrigin(usable, width, height + titleBarHeight());
    origin.y += titleBarHeight();
    if (position) {
      origin = {.x = usable.x + position->x, .y = usable.y + position->y};
      switch (position->anchor) {
      case WindowPositionAnchor::TopLeft:
        break;
      case WindowPositionAnchor::TopRight:
        origin.x = usable.x + usable.width - width - position->x;
        break;
      case WindowPositionAnchor::BottomLeft:
        origin.y = usable.y + usable.height - height - position->y;
        break;
      case WindowPositionAnchor::BottomRight:
        origin.x = usable.x + usable.width - width - position->x;
        origin.y = usable.y + usable.height - height - position->y;
        break;
      case WindowPositionAnchor::Top:
        origin.x = usable.x + (usable.width - width) / 2 + position->x;
        break;
      case WindowPositionAnchor::Bottom:
        origin.x = usable.x + (usable.width - width) / 2 + position->x;
        origin.y = usable.y + usable.height - height - position->y;
        break;
      case WindowPositionAnchor::Left:
        origin.y = usable.y + (usable.height - height) / 2 + position->y;
        break;
      case WindowPositionAnchor::Right:
        origin.x = usable.x + usable.width - width - position->x;
        origin.y = usable.y + (usable.height - height) / 2 + position->y;
        break;
      case WindowPositionAnchor::Center:
        origin.x = usable.x + (usable.width - width) / 2 + position->x;
        origin.y = usable.y + (usable.height - height) / 2 + position->y;
        break;
      }
      origin = clampFloatingOrigin(origin, {.x = 0, .y = 0, .width = width, .height = height}, usable);
    }
    return keepTitleBarReachable(origin, titleBarHeight(), usable);
  }

  void View::placeInUsableArea(const std::optional<WindowPosition>& position) {
    if (attached()) {
      return;
    }
    const wlr_box usable = floatingUsableArea();

    std::optional<std::array<int, 2>> placementSize;
    const bool automatic = !position
        && transientParent() == nullptr
        && m_workspace != nullptr
        && m_workspace->layoutMode() == LayoutMode::Floating
        && !m_opening.rule().defaultFloatingWidth
        && !m_opening.rule().defaultFloatingWidthPx
        && !m_opening.rule().defaultFloatingHeight
        && !m_opening.rule().defaultFloatingHeightPx
        && !scheduledFullscreen()
        && !scheduledMaximized();
    wlr_box frameArea = usable;
    if (automatic) {
      const auto& layout = m_workspace->layoutConfig();
      // floatingMarginArea pads for a content box; frameArea holds the whole frame, so only the gap insets it.
      const wlr_box inside = applyLayoutStruts(usable, layout.struts);
      const int pad = layout.gap;
      const int border = borderInset();
      const int bar = titleBarHeight();
      if (inside.width - 2 * pad > 2 * border && inside.height - 2 * pad > bar + 2 * border) {
        frameArea = {
            .x = inside.x + pad,
            .y = inside.y + pad,
            .width = inside.width - 2 * pad,
            .height = inside.height - 2 * pad,
        };
      }
      const auto [width, height] = floatingSize();
      if (const auto fitted = fitFloatingOpeningContent(width, height, bar, border, frameArea)) {
        const SizeHints hints = sizeHints();
        placementSize = std::array{clampWidth((*fitted)[0], hints), clampHeight((*fitted)[1], hints)};
        requestFloatingSize((*placementSize)[0], (*placementSize)[1]);
      }
    }
    std::optional<FloatingPoint> origin = getFloatingPosition(frameArea, position, placementSize);
    if (!origin) {
      return;
    }
    if (position) {
      m_floating.rememberPositionFraction(*origin, usable);
    } else if (passiveXwaylandUtility()) {
      const XwaylandRegion region = m_model.ports.xwayland->ordinaryRegionAtX(m_xsurface->x, m_xsurface->y);
      setPosition(region.toLayoutX(m_xsurface->x), region.toLayoutY(m_xsurface->y));
      return;
    } else if (const View* parent = transientParent()) {
      // Where the parent is headed, not where its node is mid-animation right after it mapped. A fullscreen parent
      // shows over any panel, so the whole output counts as visible for it.
      const wlr_box shownIn = parent->scheduledFullscreen() ? parent->fullscreenArea() : usable;
      const wlr_box& geo = committedContentBox();
      const int width = geo.width > 0 ? geo.width : usable.width;
      const int height = geo.height > 0 ? geo.height : usable.height;
      origin = centeredOverShown(parent->targetBox(), shownIn, width, height);
    } else if (m_workspace != nullptr && m_workspace->layoutMode() == LayoutMode::Floating) {
      const int border = borderInset();
      const int bar = titleBarHeight();
      int step = floatingCascadeStep(bar, border);
      std::vector<wlr_box> taken;
      const auto& stack = m_workspace->floatingStack();
      for (const View* other : std::views::reverse(stack)) {
        if (other != this
            && other->mapped()
            && other->floating()
            && other->positioned()
            && !other->pinned()
            && !other->scheduledFullscreen()) {
          const int otherBorder = other->borderInset();
          const int otherBar = other->titleBarHeight();
          const auto [otherWidth, otherHeight] = other->floatingSize();
          taken.push_back({
              .x = other->layoutTargetX() - otherBorder,
              .y = other->layoutTargetY() - otherBar - otherBorder,
              .width = otherWidth + 2 * otherBorder,
              .height = otherHeight + otherBar + 2 * otherBorder,
          });
          step = std::max(step, floatingCascadeStep(otherBar, otherBorder));
        }
      }
      const auto [width, height] = placementSize.value_or(floatingSize());
      const FloatingPoint frame = cascadeOrigin(
          {.x = origin->x - border, .y = origin->y - bar - border}, taken, step, frameArea, width + 2 * border,
          height + bar + 2 * border
      );
      origin = {.x = frame.x + border, .y = frame.y + bar + border};
    }
    *origin = keepTitleBarReachable(*origin, titleBarHeight(), usable);
    // A window that opens while the on-screen keyboard shows starts above it, where it fits. Its remembered place is
    // the one without the keyboard.
    const wlr_box clear = maximizedUsableArea();
    const int height = placementSize.value_or(floatingSize())[1];
    const int border = borderInset();
    if (clear.height < usable.height && height > 0 && height + titleBarHeight() + 2 * border <= clear.height) {
      origin->y = std::min(origin->y, clear.y + clear.height - height - border);
    }
    setPosition(origin->x, origin->y);
  }

  void View::requestFloatingSize(int width, int height) {
    m_placeWhenClientSized = false;
    if (m_floating.pendingSize() == std::optional{std::array{width, height}}) {
      return;
    }
    m_floating.setPendingSize(width, height);

    // Replace queued pointer targets without flooding a client retaining its buffer.
    if (m_floatingSizeConfigure && m_floatingSizeConfigure->throttled) {
      return;
    }
    sendFloatingSize(width, height);
  }

  void View::sendFloatingSize(int width, int height) {
    const wlr_box content = committedContentBox();
    const wlr_surface* surface = rootSurface();
    const bool pointerResize = !tiled() && m_model.ports.pointer->isResizingView(this);
    m_xwaylandResizeConfigurePending = pointerResize && m_xsurface != nullptr;
    const uint32_t serial = configureSize(width, height);
    m_floating.recordSizeRequest(width, height, serial);
    m_floatingSizeConfigure = FloatingSizeConfigure{
        .size = {width, height},
        .base = {content.width, content.height},
        .serial = serial,
        .surfaceSeq = surface != nullptr ? surface->current.seq : 0,
        .supplied = false,
        .throttled = pointerResize && (width != content.width || height != content.height),
    };
  }

  void View::trackDeclaredGeometry() {
    const wlr_surface* surface = rootSurface();
    if (m_toplevel == nullptr || surface == nullptr) {
      return;
    }
    const wlr_box& geometry = geometryBox();
    const ClientSize drawn{.width = surface->current.width, .height = surface->current.height};
    const bool redrawn = drawn.width != m_drawnSize.width || drawn.height != m_drawnSize.height;
    const ClientSize asked = currentSize();
    if (!wlr_box_equal(&geometry, &m_declaredGeometry)) {
      m_staleGeometry.reset();
    } else if (redrawn
        && asked.width > 0
        && asked.height > 0
        && (asked.width != geometry.width || asked.height != geometry.height)) {
      m_staleGeometry = geometry;
    }
    m_declaredGeometry = geometry;
    m_drawnSize = drawn;
  }

  void View::commitFloatingSize() {
    if (!m_floatingSizeConfigure || !configureSettled(m_floatingSizeConfigure->serial)) {
      return;
    }
    FloatingSizeConfigure& sent = *m_floatingSizeConfigure;
    const wlr_surface* surface = rootSurface();
    if (m_toplevel != nullptr
        && surface != nullptr
        && surface->current.seq != sent.surfaceSeq
        && (surface->current.committed & WLR_SURFACE_STATE_BUFFER) != 0
        && surface->buffer != nullptr) {
      // A same-sized buffer answers a constrained resize only after an acknowledged configure serial. Xwayland can
      // still commit buffers at the old size while its new X pixmap is being created.
      sent.supplied = true;
    }
    const wlr_box content = committedContentBox();
    if (!sent.throttled || !floatingSizeResponseUsable({content.width, content.height}, sent.base, sent.supplied)) {
      return;
    }
    sent.throttled = false;
    if (const auto pending = m_floating.pendingSize(); pending && *pending != sent.size) {
      sendFloatingSize((*pending)[0], (*pending)[1]);
    } else if (m_xsurface != nullptr) {
      syncXwaylandConfigure();
    }
  }

  void View::clearFloatingSizeRequest() {
    m_floating.clearSizeRequest();
    m_placeWhenClientSized = false;
    m_floatingSizeConfigure.reset();
    m_openingFloatingSize.reset();
    m_xwaylandResizeConfigurePending = false;
  }

  std::array<int, 2> View::floatingSize() const {
    if (openingAnimationActive() && m_openingFloatingSize) {
      return *m_openingFloatingSize;
    }
    if (const auto& pending = m_floating.pendingSize()) {
      return *pending;
    }
    const wlr_box content = committedContentBox();
    return {content.width, content.height};
  }

  std::optional<std::array<int, 2>> View::floatingAxisBasis(bool width) const {
    if (!mapped() || tiled()) {
      return std::nullopt;
    }
    const wlr_box usable = floatingUsableArea();
    const auto [basisWidth, basisHeight] = floatingSize();
    const int basis = width ? basisWidth : basisHeight;
    const int extent = width ? usable.width : usable.height;
    if (extent <= 0 || basis <= 0) {
      return std::nullopt;
    }
    return std::array{basis, extent};
  }

  std::optional<double> View::floatingFraction(bool width) const {
    const auto axis = floatingAxisBasis(width);
    if (!axis) {
      return std::nullopt;
    }
    return floatingSizeFraction((*axis)[0], (*axis)[1]);
  }

  bool View::resizeFloatingFractions(
      const std::optional<double>& widthFraction, const std::optional<double>& heightFraction
  ) {
    if (!mapped() || tiled() || currentFullscreen() || scheduledFullscreen()) {
      return false;
    }
    const wlr_box usable = floatingUsableArea();
    if (usable.width <= 0 || usable.height <= 0) {
      return false;
    }
    const SizeHints hints = sizeHints();
    const auto [basisWidth, basisHeight] = floatingSize();
    const int width =
        widthFraction ? clampWidth(floatingFractionSize(*widthFraction, usable.width), hints) : basisWidth;
    const int height =
        heightFraction ? clampHeight(floatingFractionSize(*heightFraction, usable.height), hints) : basisHeight;
    if (width <= 0 || height <= 0) {
      return false;
    }
    clearSnapState();
    dropMaximizedForResize();
    requestFloatingSize(width, height);
    beginResizeAnimation(width, height);
    clampFloatingPositionForSize(width, height);
    return true;
  }

  std::array<int, 2> View::ruleFloatingSize(const ResolvedWindowRule& rule, const wlr_box& usable) const {
    const SizeHints hints = sizeHints();
    int width = 0;
    int height = 0;
    if (rule.defaultFloatingWidthPx) {
      width = clampWidth(*rule.defaultFloatingWidthPx, hints);
    } else if (rule.defaultFloatingWidth && usable.width > 0) {
      width = clampWidth(floatingFractionSize(*rule.defaultFloatingWidth, usable.width), hints);
    }
    if (rule.defaultFloatingHeightPx) {
      height = clampHeight(*rule.defaultFloatingHeightPx, hints);
    } else if (rule.defaultFloatingHeight && usable.height > 0) {
      height = clampHeight(floatingFractionSize(*rule.defaultFloatingHeight, usable.height), hints);
    }
    return {width, height};
  }

  std::array<int, 2> View::floatingRestoreSize() const {
    if (m_floating.size()) {
      return *m_floating.size();
    }
    // First-time floats prefer the last acked or scheduled configure size,
    // then fall back to the layout target and committed geometry.
    int width = currentSize().width;
    int height = currentSize().height;
    if (width <= 0 || height <= 0) {
      width = scheduledSize().width;
      height = scheduledSize().height;
    }
    if ((width <= 0 || height <= 0) && m_workspace != nullptr) {
      const wlr_box target = m_workspace->layout().targetBox(this);
      if (target.width > 0 && target.height > 0) {
        const SizeHints hints = sizeHints();
        width = clampWidth(target.width, hints);
        height = clampHeight(target.height, hints);
      }
    }
    if (width <= 0 || height <= 0) {
      const wlr_box& geo = committedContentBox();
      width = geo.width;
      height = geo.height;
    }
    return {width, height};
  }

  void View::beginFloatingResize(uint32_t edges) {
    releaseOpeningPresentation(false, true);
    clearSnapState();
    cancelPositionAnimation();
    const wlr_box box{layoutX(), layoutY(), m_presentation.width(), m_presentation.height()};
    m_floating.beginResize(box, edges);
    resizeFloating(box);
  }

  void View::resizeFloating(const wlr_box& box) {
    m_deferXwaylandConfigure = true;
    requestFloatingSize(box.width, box.height);
    m_presentation.snapTo(box.width, box.height);
    setPosition(box.x, box.y);
    presentBox(box);
    m_deferXwaylandConfigure = false;
    if (m_xsurface != nullptr) {
      syncXwaylandConfigure();
    }
    scheduleFrame();
  }

  void View::resizeFloatingEdge(uint32_t edges, double delta) {
    // Mirror the guard set of resizeFloatingFractions: a fullscreen view owns its
    // size, a tiled one has no floating box, and a view with no usable area has
    // nothing to size against.
    if (!mapped() || tiled() || currentFullscreen() || scheduledFullscreen()) {
      return;
    }
    const wlr_box usable = floatingUsableArea();
    if (usable.width <= 0 || usable.height <= 0) {
      return;
    }
    const bool widthAxis = (edges & (WLR_EDGE_LEFT | WLR_EDGE_RIGHT)) != 0;
    const auto current = floatingFraction(widthAxis);
    if (!current) {
      return;
    }
    // The same 0.1 fraction floor the fraction path enforces, so a hint-less
    // client cannot collapse to a single pixel.
    const double target = std::clamp(*current + delta, 0.1, 1.0);
    const SizeHints hints = sizeHints();
    const auto [basisWidth, basisHeight] = floatingSize();
    // A pending size and the position animation target form one logical box.
    // Anchor that box rather than the in-flight scene node, so repeated actions
    // keep the same far edge while the previous resize is still animating.
    const wlr_box anchor{
        .x = layoutTargetX(),
        .y = layoutTargetY(),
        .width = basisWidth,
        .height = basisHeight,
    };
    const int width = widthAxis ? clampWidth(floatingFractionSize(target, usable.width), hints) : basisWidth;
    const int height = widthAxis ? basisHeight : clampHeight(floatingFractionSize(target, usable.height), hints);
    if (width <= 0 || height <= 0) {
      return;
    }
    // Pin the edge opposite the named one, then take the same steps as the fraction path: drop a maximize, animate the
    // change, keep the window on screen. The origin animates with the size (same duration and curve), so the opposite
    // edge stays put while the client catches up.
    //
    // The anchor session stays open until the client answers the configure, so a commit at a different size still
    // recomputes the origin from the actual geometry. finishFloatingResize ends the session but keeps the anchor until
    // the request settles; that commit re-pins the edge and retires the anchor.
    const FloatingPoint anchoredOrigin =
        anchoredContentOrigin(anchor, edges, {.x = 0, .y = 0, .width = width, .height = height});
    m_floating.beginResize(anchor, edges);
    clearSnapState();
    dropMaximizedForResize();
    requestFloatingSize(width, height);
    beginResizeAnimation(width, height);
    animateTo(anchoredOrigin.x, anchoredOrigin.y);
    clampFloatingPositionForSize(width, height);
    finishFloatingResize();
  }

  void View::finishFloatingResize() {
    m_floating.endResize();
    const auto pending = m_floating.pendingSize();
    const bool queued = m_floatingSizeConfigure
        && m_floatingSizeConfigure->throttled
        && pending
        && *pending != m_floatingSizeConfigure->size;
    if (m_floatingSizeConfigure) {
      m_floatingSizeConfigure->throttled = false;
    }
    if (mapped() && queued) {
      // A client may redraw only after release. Flush the final target once.
      sendFloatingSize((*pending)[0], (*pending)[1]);
      m_floatingSizeConfigure->throttled = false;
    }
    if (mapped() && m_xsurface != nullptr) {
      syncXwaylandConfigure();
    }
    m_xwaylandResizeConfigurePending = false;
  }

  void View::syncFloatingResizePosition() {
    // An attached dialog resizes around its centre, which its parent's layoutAttachments() keeps.
    if (!m_floating.anchor() || attached()) {
      return;
    }
    if (sizeGrabActive() || sizeAnimating() || m_posX.animating() || m_posY.animating()) {
      // Client commits cannot reposition a pointer box or retarget its trajectory.
      return;
    }
    const auto [width, height] = floatingSize();
    const FloatingPoint content =
        anchoredContentOrigin(*m_floating.anchor(), m_floating.edges(), {0, 0, width, height});
    setPosition(content.x, content.y);
  }

  void View::adoptFloatingClientSize() {
    if (tiled()
        || !mapped()
        || scheduledFullscreen()
        || scheduledMaximized()
        || snapSpot()
        || sizeGrabTracksPointer()) {
      return;
    }
    if (openingAnimationActive()) {
      // The window takes its place once it is open. Until then a configure for another reason must already carry the
      // client's own size, or the client reads it as a refusal.
      const wlr_box geo = committedContentBox();
      const bool settled = !m_floatingSizeConfigure || configureSettled(m_floatingSizeConfigure->serial);
      const ClientSize scheduled = scheduledSize();
      if (settled && geo.width > 0 && geo.height > 0 && (scheduled.width != geo.width || scheduled.height != geo.height)) {
        if (!m_openingRequest) {
          m_openingRequest = scheduled;
        }
        adoptScheduledSize(geo.width, geo.height);
      }
      return;
    }
    const auto openingRequest = std::exchange(m_openingRequest, std::nullopt);
    const auto requested = m_floating.pendingSize();
    const auto anchor = m_floating.anchor();
    const uint32_t edges = m_floating.edges();
    if (!retireFloatingSizeRequest()) {
      return;
    }
    const wlr_box geo = committedContentBox();
    if (geo.width <= 0 || geo.height <= 0) {
      return;
    }
    const auto own = std::exchange(m_ownFloatSize, ClientSize{.width = geo.width, .height = geo.height});
    const auto openingSize = m_openingFloatingSize;
    m_openingFloatingSize.reset();
    const bool placeNew = std::exchange(m_placeWhenClientSized, false) && !m_model.ports.pointer->isDraggingView(this);
    if ((requested && (geo.width != (*requested)[0] || geo.height != (*requested)[1]))
        || (openingSize && (geo.width != (*openingSize)[0] || geo.height != (*openingSize)[1]))) {
      beginResizeAnimation(geo.width, geo.height);
      if (anchor && !attached()) {
        const FloatingPoint origin = anchoredContentOrigin(*anchor, edges, geo);
        animateTo(origin.x, origin.y);
      }
    }
    if (const ClientSize before = openingRequest.value_or(scheduledSize());
        before.width != geo.width || before.height != geo.height) {
      // Once the latest compositor size request is committed, a floating
      // client owns its size. Direct assignment avoids an echo configure.
      adoptScheduledSize(geo.width, geo.height);
      const wlr_box usable = floatingUsableArea();
      if (!placeNew && !requested && !openingSize && pinned() && !attached() && own) {
        const wlr_box was{.x = layoutTargetX(), .y = layoutTargetY(), .width = own->width, .height = own->height};
        const FloatingPoint origin = nearEdgeOrigin(was, geo.width, geo.height, usable);
        setPosition(origin.x, origin.y);
        rememberFloatingPosition();
      } else if (placeNew) {
        placeInUsableArea(m_opening.rule().defaultPosition);
      } else if (!requested
          && !openingSize
          && m_workspace != nullptr
          && m_workspace->layoutMode() == LayoutMode::Floating
          && !m_floating.restoredOrigin(usable)
          && transientParent() == nullptr) {
        placeInUsableArea();
      } else {
        if (openingSize
            && (geo.width != (*openingSize)[0] || geo.height != (*openingSize)[1])
            && !anchor
            && !attached()
            && m_workspace != nullptr
            && m_workspace->layoutMode() == LayoutMode::Floating
            && !m_opening.rule().defaultPosition
            && !m_floating.restoredOrigin(usable)
            && transientParent() == nullptr) {
          // The automatic place was for the size it opened with; a new shape keeps its center.
          animateTo(
              layoutTargetX() + ((*openingSize)[0] - geo.width) / 2,
              layoutTargetY() + ((*openingSize)[1] - geo.height) / 2
          );
          rememberFloatingPosition();
        } else if (!anchor) {
          keepGrownFloatInside(before, {.width = geo.width, .height = geo.height}, requested || openingSize);
        }
        if (!openingSize) {
          clampFloatingPosition();
        } else if (const auto clamped =
                       floatingClampTarget({layoutTargetX(), layoutTargetY()}, geo.width, geo.height, false)) {
          animateTo(clamped->x, clamped->y);
        }
      }
    } else if (placeNew) {
      placeInUsableArea(m_opening.rule().defaultPosition);
    }
  }

  void View::syncFloatingSurfaceClip() {
    if (tiled() || scheduledFullscreen()) {
      return;
    }
    const wlr_box& geo = geometryBox();
    int width = scheduledSize().width;
    int height = scheduledSize().height;
    if (width <= 0) {
      width = currentSize().width;
    }
    if (height <= 0) {
      height = currentSize().height;
    }
    // Electron often keeps a wide buffer while tiled; without a clip, toggling float
    // would suddenly show the full surface.
    if (width > 0 && height > 0 && (geo.width > width || geo.height > height)) {
      const wlr_box clip{geo.x, geo.y, std::min(geo.width, width), std::min(geo.height, height)};
      setSurfaceTreeClip(&clip);
    } else {
      setSurfaceTreeClip(nullptr);
    }
    updateBlur();
    updateShadow();
  }
} // namespace andromeda
