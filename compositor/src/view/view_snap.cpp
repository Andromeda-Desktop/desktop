#include "config/config.h"
#include "config/resolve.h"
#include "model/model_context.h"
#include "model/model_events.h"
#include "model/pointer_port.h"
#include "view/size_hints.h"
#include "view/view.h"
#include "view/view_internal.h"
#include "view/windows.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"

namespace andromeda {
  bool View::canSnap() const {
    const ScratchpadManager* scratchpad = m_model.windows.scratchpads();
    return mapped()
        && !tiled()
        && !attached()
        && !placedPinned()
        && !scheduledFullscreen()
        && !currentFullscreen()
        && (scratchpad == nullptr || !scratchpad->contains(this));
  }

  std::optional<wlr_box> View::floatingSnappedBox(
      const SnapSpot& spot, const wlr_box& usable, const KeyboardRoom& keyboard, const ResolvedLayoutConfig* layout
  ) const {
    const auto resolved = layout != nullptr ? *layout
        : m_workspace != nullptr            ? m_workspace->layoutConfig()
                                            : resolveGlobalLayout(config());
    const wlr_box tile = snapSpotBox(floatingMarginArea(usable, &resolved), spot, resolved.totalGap);
    // Snapping leaves maximize-to-edges, which makes the title bar visible again.
    const int bar = wantsTitleBar(titleBarModeFor(m_titleBarMode, m_workspace)) ? windowTitleBarHeight() : 0;
    if (tile.width <= 0 || tile.height <= bar) {
      return std::nullopt;
    }
    wlr_box content = contentBoxInTile(tile, bar);
    const SizeHints hints = sizeHints();
    if (hints.minWidth > content.width || hints.minHeight > content.height) {
      return std::nullopt;
    }
    // Beside the on-screen keyboard it is smaller, unless the window cannot be: it stays snapped, under the keyboard.
    if (const wlr_box beside = contentBoxInTile(keyboard.grown(resolved.edgePad).beside(tile), bar);
        hints.minWidth <= beside.width && hints.minHeight <= beside.height) {
      content = beside;
    }
    const int width = clampWidth(content.width, hints);
    const int height = clampHeight(content.height, hints);
    return wlr_box{
        .x = content.x + (content.width - width) / 2,
        .y = content.y + (content.height - height) / 2,
        .width = width,
        .height = height,
    };
  }

  bool View::snapTo(const SnapSpot& spot, std::optional<FloatingPoint> restoreOrigin) {
    if (!canSnap()) {
      return false;
    }
    if (snapSpot() == spot) {
      unsnap();
      return true;
    }
    const auto box = floatingSnappedBox(spot, floatingUsableArea(), homeKeyboard());
    if (!box) {
      return false;
    }
    if (!snapSpot()) {
      const auto [width, height] = floatingSize();
      FloatRestore restore = m_floatReturn.maximize().value_or(
          wlr_box{.x = layoutTargetX(), .y = layoutTargetY(), .width = width, .height = height}
      );
      if (wlr_box* box = std::get_if<wlr_box>(&restore); box != nullptr && restoreOrigin) {
        box->x = restoreOrigin->x;
        box->y = restoreOrigin->y;
      }
      m_floatReturn.setSnap(width > 0 && height > 0 ? std::optional(restore) : std::nullopt);
    }
    dropMaximizedForResize();
    transitionPlacement({.event = PlacementEvent::Snap, .spot = spot});
    m_floatReturn.placeSnapped(*box);
    requestFloatingSize(box->width, box->height);
    beginResizeAnimation(box->width, box->height);
    animateTo(box->x, box->y);
    syncSsdFrame();
    m_model.ports.events->windowsChanged();
    return true;
  }

  void View::clearSnapState() {
    if (snapSpot()) {
      m_model.ports.events->windowsChanged();
    }
    transitionPlacement({.event = PlacementEvent::Unsnap});
    m_floatReturn.clearSnap();
  }

  void View::unsnap(bool animate) {
    if (!snapSpot() || !canSnap()) {
      return;
    }
    const std::optional<FloatRestore> restore = m_floatReturn.snap();
    clearSnapState();
    dropMaximizedForResize();
    if (!restore) {
      return;
    }
    restoreFloat(*restore, animate);
    rememberFloatingPosition();
  }

  void View::refitFloatingSnapped(bool animate) {
    if (!snapSpot() || !canSnap() || scheduledMaximized() || m_model.ports.pointer->isDraggingView(this)) {
      return;
    }
    const auto box = floatingSnappedBox(*snapSpot(), floatingUsableArea(), homeKeyboard());
    if (!box) {
      unsnap();
      return;
    }
    if (m_floatReturn.snappedAt(*box)) {
      return;
    }
    m_floatReturn.placeSnapped(*box);
    requestFloatingSize(box->width, box->height);
    if (animate) {
      beginResizeAnimation(box->width, box->height);
      animateTo(box->x, box->y);
    } else {
      setPosition(box->x, box->y);
    }
    syncFloatingSurfaceClip();
  }
} // namespace andromeda
