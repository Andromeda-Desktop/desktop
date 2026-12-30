#include "config/effects.h"
#include "core/animation.h"
#include "core/animation_loop.h"
#include "core/log.h"
#include "design_tokens.h"
#include "input/cursor.h"
#include "input/seat.h"
#include "layer/layer_surface.h"
#include "layout/scrolling.h"
#include "output/output.h"
#include "overview/overview.h"
#include "overview/overview_internal.h"
#include "scene/animation_settings.h"
#include "scene/appearance_settings.h"
#include "scene/buffer_copy.h"
#include "scene/effect_draw.h"
#include "scene/effect_registry.h"
#include "scene/ssd_frame.h"
#include "scene/surface_blur.h"
#include "server/color_manager.h"
#include "server/dsk_surface.h"
#include "server/server.h"
#include "view/close_snapshots.h"
#include "view/view.h"
extern "C" {
#include <andromedafx/render/effect.h>
}
#include "view/view_internal.h"
// clang-format off
#include <algorithm>
#include <cmath>
#include <utility>
#include "wlr.h"
// clang-format on
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "xwayland/xwayland.h"

namespace andromeda {
  namespace {
    // A closing window's picture must not take clicks meant for the window under it.
    void makeInert(wlr_scene_node* node) {
      if (node->type == WLR_SCENE_NODE_BUFFER) {
        wlr_scene_buffer_from_node(node)->point_accepts_input = ovimpl::rejectInput;
      } else if (node->type == WLR_SCENE_NODE_RECT) {
        wlr_scene_rect_from_node(node)->accepts_input = false;
      } else if (node->type == WLR_SCENE_NODE_TREE) {
        wlr_scene_node* child = nullptr;
        wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) {
          makeInert(child);
        }
      }
    }

    constexpr Logger kLog("view");
  } // namespace

  using view_detail::toplevelSurfaceTreeNode;

  void View::cancelPositionAnimation() {
    // Freeze wherever the node currently sits; callers use this to take over
    // positioning (drags, layout snaps) without a jump.
    m_posX.snap(layoutX());
    m_posY.snap(layoutY());
  }

  FadeFacts View::fadeFacts() const {
    return {
        .animating = m_fade.animating() && !scaleOnlyOpening(),
        .customEffect = m_customFade,
        .builtinEffect = !m_inScratchpad && effectRegistry().lifecycleEffect(AnimationEvent::WindowsIn) != nullptr,
        .alphaEquivalent = fadeInPlace(),
        .slideStyle = !m_inScratchpad
            && animationSettings().windowsIn.style == "slide"
            && effectRegistry().animationEffect(AnimationEvent::WindowsIn) == nullptr,
    };
  }

  bool View::fadeComposited() const { return effectDraw(fadeFacts()) == EffectDraw::Composited; }

  bool View::joinsGlass(wlr_surface* surface) const {
    struct Found {
      wlr_surface* surface;
      wlr_scene_buffer* buffer = nullptr;
    } found{surface};
    wlr_scene_node_for_each_buffer(
        &m_contentTree->node,
        [](wlr_scene_buffer* buffer, int /*sx*/, int /*sy*/, void* data) {
          auto* found = static_cast<Found*>(data);
          const wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
          if (sceneSurface != nullptr && sceneSurface->surface == found->surface) {
            found->buffer = buffer;
          }
        },
        &found
    );
    const ClientSize size = currentSize();
    const wlr_box box{.x = layoutX(), .y = layoutY(), .width = size.width, .height = size.height};
    return found.buffer != nullptr && std::ranges::all_of(m_server->outputs(), [&](const auto& output) {
             const wlr_box screen = output->layoutBox();
             wlr_box shared{};
             return output->sceneOutput() == nullptr
                 || !wlr_box_intersection(&shared, &box, &screen)
                 || wlr_scene_buffer_joins_glass(found.buffer, output->sceneOutput());
           });
  }

  // The built-in fade of one surface with no subsurface, popup, title bar or chrome, and no glass or glass that is
  // drawn with it: no node covers another, so each node drawn at the fade alpha gives the composited pixels without the
  // offscreen pass.
  bool View::fadeInPlace() const {
    wlr_surface* surface = rootSurface();
    if (m_customFade || surface == nullptr) {
      return false;
    }
    if (restoresAlpha()) {
      return true;
    }
    wlr_subsurface* child;
    wl_list_for_each(child, &surface->current.subsurfaces_below, current.link) {
      if (child->surface->mapped) {
        return false;
      }
    }
    wl_list_for_each(child, &surface->current.subsurfaces_above, current.link) {
      if (child->surface->mapped) {
        return false;
      }
    }
    return titleBarHeight() == 0
        && m_chromeAttachment == nullptr
        && (m_toplevel == nullptr || wl_list_empty(&m_toplevel->base->popups))
        && opacityWithoutFade() >= 1.0F
        && shapeCoversSurface()
        && shapeGlassState() == nullptr
        && !m_decoration.glassApartFromContent(surface, geometryBox(), clientBlurRegion(surface), joinsGlass(surface));
  }

  float View::opacityWithoutFade() const {
    const float ruleOpacity = scheduledFullscreen() && appearanceSettings().opaqueFullscreen ? 1.0F : m_ruleOpacity;
    return ruleOpacity * overlayOpacity() * static_cast<float>(m_dragOpacity.current() * m_focusDim.current());
  }

  float View::effectiveOpacity() const {
    // Overshooting curves can push this past [0, 1]; wlr_scene_buffer_set_opacity asserts.
    const float fade = fadeComposited() ? 1.0F : m_fadeAlpha;
    return std::clamp(fade * opacityWithoutFade(), 0.0F, 1.0F);
  }

  bool View::shapeCoversSurface() const {
    wlr_surface* surface = rootSurface();
    if (m_xsurface != nullptr) {
      if (const pixman_region32_t* shape = m_server->xwayland()->surfaceShape(surface)) {
        const pixman_box32_t bounds{0, 0, surface->current.width, surface->current.height};
        return pixman_region32_contains_rectangle(shape, &bounds) == PIXMAN_REGION_IN;
      }
    }
    return true;
  }

  bool View::fullscreenOpaque() const {
    if (!shapeCoversSurface()) {
      return false;
    }
    if (appearanceSettings().opaqueFullscreen) {
      return true;
    }
    return contentOpaque();
  }

  bool View::contentOpaque() const {
    wlr_surface* surface = rootSurface();
    if (m_ruleOpacity < 1.0F) {
      return false;
    }
    if (const wlr_alpha_modifier_surface_v1_state* clientAlpha = wlr_alpha_modifier_v1_get_surface_state(surface);
        clientAlpha != nullptr && clientAlpha->multiplier < 1.0) {
      return false;
    }
    const wlr_box& geometry = geometryBox();
    return geometry.width <= 0 || geometry.height <= 0 || !surfaceTransparent(surface, geometry);
  }

  void View::setFadeAlpha(float alpha) {
    // Overshooting curves can push this out of range; wlr_scene_buffer_set_opacity asserts opacity is in [0, 1].
    m_fadeAlpha = scaleOnlyOpening() ? 1.0F : std::clamp(alpha, 0.0F, 1.0F);
    applyEffectiveOpacity();
    const float effective = effectiveOpacity();
    m_decoration.setBorderRawColor(m_borderColorAnim.current(), effective);
    // The analytic fallback still follows the lifecycle fade. Shader-shaped
    // shadows get their opacity from captured pixels instead of this multiplier.
    const float shadowOpacity = fadeComposited() ? effective * m_fadeAlpha : effective;
    m_decoration.setAlpha(shadowOpacity, m_fadeAlpha * overlayOpacity());
    if (shapeGlassState() != nullptr) {
      updateShapeGlass();
    }
    if (m_chromeAttachment != nullptr) {
      m_chromeAttachment->setAlpha(chromeAlpha());
    }
    if (m_ssdFrame != nullptr)
      m_ssdFrame->setAlphas(chromeAlpha(), m_fadeAlpha * overlayOpacity());
    if (m_agentMark != nullptr)
      m_agentMark->setAlpha(chromeAlpha());
  }

  void View::setOverviewOpacity(float opacity) {
    const float clamped = std::clamp(opacity, 0.0F, 1.0F);
    if (clamped == m_overviewOpacity) {
      return;
    }
    m_overviewOpacity = clamped;
    setFadeAlpha(m_fadeAlpha);
    syncModalShade();
  }

  void View::setPeekHidden(bool hidden) {
    const double target = hidden ? 0.0 : 1.0;
    if (m_peekFade.target() == target) {
      return;
    }
    const auto& animation = animationSettings();
    if (animation.enabled && shown()) {
      m_peekFade.steerSpring(target, motionSpring(hidden ? Tokens::springFadeOut : Tokens::springFade));
      scheduleFrame();
    } else {
      m_peekFade.snap(target);
      peekFadeSettled();
    }
    setFadeAlpha(m_fadeAlpha);
    syncModalShade();
  }

  void View::peekFadeSettled() {
    // A window below full opacity gets a glass node (SurfaceBlur::update); decide again at the fade's end, so a window
    // back at full opacity drops the node instead of keeping it until its next commit.
    if (mapped()) {
      updateBlur();
    }
  }

  void View::applyEffectiveOpacity() {
    if (m_sceneTree == nullptr) {
      return;
    }
    if (m_heldFrame) {
      for (const HeldFrame::Buffer& buffer : m_heldFrame->buffers) {
        wlr_scene_buffer_set_opacity(buffer.node, buffer.opacity * effectiveOpacity());
      }
    }
    // Popups hang beside the window's own surfaces, so a held frame hides only the latter.
    wlr_scene_node* surfaces = toplevelSurfaceTreeNode(m_contentTree, rootSurface());
    const bool hidden = m_heldFrame && m_heldFrame->until != HeldFrame::Until::Beside;
    if (!wlr_scene_node_set_surface_opacity(&m_contentTree->node, effectiveOpacity())
        || (surfaces != nullptr && !wlr_scene_node_set_surface_opacity(surfaces, hidden ? 0.0F : 1.0F))) {
      kLog.error("failed to store compositor surface opacity");
      wl_resource_post_no_memory(rootSurface()->resource);
    }
  }

  void View::cancelFadeAnimation() {
    m_fade.snap(1.0);
    setFadeAlpha(1.0F);
    releaseOpeningPresentation();
  }

  bool View::openingAnimationActive() const {
    return mapped() && !m_inScratchpad && m_fade.animating() && m_fade.target() > m_fade.from() && !sizeGrabActive();
  }

  void View::releaseOpeningPresentation(bool completed, bool pointerTakeover) {
    if (!completed) {
      m_openingFloatingSize.reset();
    }
    if (!pointerTakeover) {
      dropOpeningInset();
    }
    if (completed) {
      adoptFloatingClientSize();
      if (mapped()) {
        syncOwnedPresentation();
      }
    }
  }

  bool View::tiledOpeningActive() const {
    return mapped()
        && !m_inScratchpad
        && tiled()
        && !layoutFullscreen()
        && m_workspace != nullptr
        && m_workspace->layout().columnOf(this) >= 0
        && m_fade.animating()
        && m_fade.target() > m_fade.from();
  }

  bool View::fullscreenOpeningActive() const {
    return mapped() && !m_inScratchpad && layoutFullscreen() && m_fade.animating() && m_fade.target() > m_fade.from();
  }

  // A fullscreen window covers what a fade would reveal, so it opens with the scale alone: no offscreen capture,
  // which costs two full-screen passes per frame on a low-end GPU. A custom open effect still runs.
  bool View::scaleOnlyOpening() const { return !m_customFade && fullscreenOpeningActive(); }

  wlr_box View::openingInsetBox(const wlr_box& box) const {
    wlr_box presented = box;
    if (openingInsetActive() && m_openingFrom) {
      // Overshoot of the open spring carries through, so the window settles into its box.
      const double progress = m_fade.current();
      presented.x = static_cast<int>(std::lround(std::lerp(m_openingFrom->x, box.x, progress)));
      presented.y = static_cast<int>(std::lround(std::lerp(m_openingFrom->y, box.y, progress)));
      presented.width = static_cast<int>(std::lround(std::lerp(m_openingFrom->width, box.width, progress)));
      presented.height = static_cast<int>(std::lround(std::lerp(m_openingFrom->height, box.height, progress)));
    } else if (openingInsetActive()) {
      const double progress = std::clamp(m_fade.current(), 0.0, 1.0);
      const double scale = std::lerp(m_openingScale, 1.0, progress);
      presented.width = static_cast<int>(std::lround(box.width * scale));
      presented.height = static_cast<int>(std::lround(box.height * scale));
      presented.x = box.x + (box.width - presented.width) / 2;
      presented.y = box.y
          + (box.height - presented.height) / 2
          + static_cast<int>(std::lround(std::lerp(m_openingSlide, 0.0, progress)));
    }
    presented.width = std::max(1, presented.width);
    presented.height = std::max(1, presented.height);
    return presented;
  }

  wlr_box View::fullscreenLayoutBox() const {
    if (m_workspace != nullptr) {
      const wlr_box box = m_workspace->fullscreenTargetBox(this);
      if (box.width > 0 && box.height > 0) {
        return box;
      }
    }
    return fullscreenArea();
  }

  std::optional<wlr_box> View::openingLayoutBox() const {
    if (!tiledOpeningActive() || m_presentedTiledBox.width <= 0 || m_presentedTiledBox.height <= 0) {
      return std::nullopt;
    }
    return m_presentedTiledBox;
  }

  void View::dropOpeningInset() {
    if (!openingInsetPending()) {
      return;
    }
    m_openingScale = 1.0;
    m_openingSlide = 0;
    m_openingFrom.reset();
    if (!mapped()) {
      return;
    }
    // The inset moved the node off its resting origin; the caller settles the size.
    if (layoutFullscreen()) {
      const wlr_box area = fullscreenLayoutBox();
      if (area.width > 0 && area.height > 0) {
        setScenePosition(area.x, area.y);
      }
      return;
    }
    if (tiled() && m_workspace != nullptr && m_workspace->layout().columnOf(this) >= 0) {
      const wlr_box slot = m_workspace->presentedTiledBox(this);
      setScenePosition(slot.x, slot.y);
    }
  }

  wlr_box View::committedContentBox() const {
    wlr_box box = geometryBox();
    // A plain float owns its size, so its declared geometry stands unless it was caught lagging a redraw.
    const bool stale = m_staleGeometry && wlr_box_equal(&*m_staleGeometry, &box);
    const bool boxed = tiled() || scheduledMaximized() || snapSpot().has_value() || stale;
    if (m_xsurface != nullptr || !boxed || currentFullscreen()) {
      return box;
    }
    const wlr_surface_state& surface = rootSurface()->current;
    const auto committed = currentSize();
    const auto drawn = [stale](int declared, int margin, int asked, int extent) {
      const int held = std::min(asked, extent - margin);
      if (stale && held > 0) {
        return held;
      }
      // An overhang no wider than the margin on the other side is the client's shadow, not content.
      return extent - margin - declared > margin ? std::max(declared, held) : declared;
    };
    // Electron can draw at the acked size and keep declaring the old one: trust what the surface holds.
    box.width = drawn(box.width, box.x, committed.width, surface.width);
    box.height = drawn(box.height, box.y, committed.height, surface.height);
    return box;
  }

  int View::presentedWidth(const wlr_box& target) const {
    if (sizeGrabActive()) {
      return target.width;
    }
    if (layoutPresentationOwned()) {
      return m_presentation.width();
    }
    if (currentFullscreen()
        || tiled()
        || m_floating.pendingSize()
        || (openingAnimationActive() && m_openingFloatingSize)) {
      return target.width;
    }
    return std::min(committedContentBox().width, target.width);
  }

  void View::trackPresentedSize(int width, int height) { m_presentation.track(width, height); }

  int View::presentedHeight(const wlr_box& target) const {
    if (sizeGrabActive()) {
      return target.height;
    }
    if (layoutPresentationOwned()) {
      return m_presentation.height();
    }
    if (currentFullscreen()
        || tiled()
        || m_floating.pendingSize()
        || (openingAnimationActive() && m_openingFloatingSize)) {
      return target.height;
    }
    return std::min(committedContentBox().height, target.height);
  }

  // Fullscreen chrome follows committed state. Transitions may scale the old buffer, while settled mismatched buffers
  // remain centered and cropped without distortion.

  void View::updateFullscreenPresentation(int width, int height) {
    // A programmed buffer is scaled to the presented box, so nothing is left to centre: the offset of a buffer that
    // does not match the box would move the crop off it, and the window would draw only its letterbox.
    wlr_box geometry = geometryBox();
    if (programsPresentedBuffers()) {
      geometry.width = width;
      geometry.height = height;
    }
    m_presentation.updateFullscreen(
        currentFullscreen(), width, height, toplevelSurfaceTreeNode(m_contentTree, rootSurface()), geometry,
        presentationSettled()
    );
  }

  bool View::presentationSettled() const {
    return !sizeAnimating() && !m_aside && (workspace() == nullptr || !workspace()->switchTransitionActive());
  }

  void View::syncOverBlack() {
    m_presentation.syncOverBlack(toplevelSurfaceTreeNode(m_contentTree, rootSurface()), presentationSettled());
  }

  void View::applyPresentedCrop(const wlr_box& content, const wlr_box& surfaceClip) {
    const bool crops = cropsPresentedSize();
    const wlr_box geometry = crops ? committedContentBox() : geometryBox();
    if (crops) {
      // Drawn 1:1 whatever size the client has reached: a larger buffer is cropped, a smaller one repeats its edge
      // pixels up to the box. Under the pointer the content stays on the top-left corner, where clients lay it out from.
      // A frame held beside the content fills the rest of the box instead.
      const bool extend = !m_heldFrame || m_heldFrame->until != HeldFrame::Until::Beside;
      const bool moving = m_layoutMotion || m_layoutPresentationHeld;
      const MotionAnchor anchor = moving && !sizeGrabTracksPointer() ? m_layoutMotionAnchor : MotionAnchor{};
      m_presentation.applyCrop(
          m_contentTree, rootSurface(), geometry, geometry, surfaceClip,
          anchor.right ? content.width - geometry.width : 0, anchor.bottom ? content.height - geometry.height : 0, extend
      );
      if (!extend) {
        // The corner box is relative to the buffers, which the crop has just moved inside the box.
        applyCornerRadius();
      }
    } else {
      m_presentation.applyCrop(
          m_contentTree, rootSurface(), geometry, content, surfaceClip, m_aside ? surfaceClip.x - geometry.x : 0,
          m_aside ? surfaceClip.y - geometry.y : 0
      );
    }
    syncXwaylandShape();
  }

  void View::resetPresentedSurface() {
    m_presentation.resetCrop(m_contentTree, rootSurface());
    // Clear the subsurface clip so the next syncViewPresentation re-applies the resting clip through a real
    // reconfigure: an unchanged clip box early-outs and would leave the animated src/dst behind.
    setSurfaceTreeClip(nullptr);
  }

  void View::applyPresentedSize() {
    // A dragged window is out of the layout's hands, so it derives its own
    // presentation instead of going through the workspace below.
    if (Cursor* cursor = m_server->cursor(); cursor != nullptr && cursor->isDraggingView(this)) {
      cursor->followGrabbedSize();
      return;
    }
    // Buffer scale + crop is derived in applyPresentation (applyPresentedCrop) via syncViewPresentation below, so the
    // animated size and the presented crop are always applied together instead of fighting over dest_size.
    const int width = m_presentation.width();
    const int height = m_presentation.height();
    updateBorderGeometry(width, height);
    if (!scheduledFullscreen()) {
      updateShadow(width, height);
    }
    updateBlur(width, height);
    syncOwnedPresentation();
  }

  void View::syncOwnedPresentation() {
    if (const Cursor* cursor = m_server->cursor(); cursor != nullptr && cursor->isDraggingView(this)) {
      applyDragPresentation();
      return;
    }
    if (m_attachedTo != nullptr) {
      m_attachedTo->layoutAttachments();
      return;
    }
    if (m_workspace != nullptr) {
      m_workspace->syncViewPresentation(this);
      return;
    }
    if (ScratchpadManager* scratchpad = m_server->scratchpadManager();
        scratchpad != nullptr && scratchpad->contains(this)) {
      scratchpad->syncViewPresentation(this);
    }
  }

  void View::applyDragPresentation() {
    // Restoring a snapped float requests its normal size before the client can redraw. Keep the entire frame at that
    // requested size throughout the grab, including commits and stationary pointer frames.
    const auto size =
        !tiled() && !sizeAnimating() ? floatingSize() : std::array{m_presentation.width(), m_presentation.height()};
    applyPresentation({
        .x = layoutX(),
        .y = layoutY() - lift(),
        .width = size[0],
        .height = size[1],
    });
  }

  void View::finishSizeAnimation() {
    if ((!currentFullscreen() && tiled()) || m_floating.pendingSize() || m_openingFloatingSize) {
      resetPresentedSurface();
      applyPresentedSize();
      return;
    }
    const wlr_box content = committedContentBox();
    m_presentation.setSize(content.width, content.height);
    resetPresentedSurface();
    updateBorderGeometry();
    updateBlur();
    updateShadow();
    syncOwnedPresentation();
  }

  void View::cancelSizeAnimation() {
    if (!layoutPresentationOwned()) {
      return;
    }
    m_layoutPresentationHeld = false;
    if (m_layoutMotion) {
      m_workspace->releaseLayoutMotion(this);
      stopLayoutMotion();
    }
    dropOpeningInset();
    const wlr_box content = committedContentBox();
    m_presentation.snapTo(content.width, content.height);
    finishSizeAnimation();
  }

  bool View::sizeGrabActive() const {
    const Cursor* cursor = m_server->cursor();
    if (cursor == nullptr) {
      return false;
    }
    return cursor->isDraggingView(this) || sizeGrabTracksPointer();
  }

  bool View::sizeGrabTracksPointer() const {
    const Cursor* cursor = m_server->cursor();
    return cursor != nullptr
        && (cursor->isResizingView(this) || cursor->isResizingWorkspace(m_workspace))
        && !tiledResizeWaitsForClient();
  }

  bool View::tiledResizeWaitsForClient() const {
    const auto& animation = animationSettings();
    return tiled() && animation.windowsResize.waitsForClient(animation.enabled);
  }

  void View::enterDragPresentation() {
    cancelPositionAnimation();
    fadeDragOpacity(appearanceSettings().dragOpacity);
    // The insert hint sits below the dragged window, out of reach of the cached background blur.
    m_decoration.setBlurLive(true);
    if (m_ssdFrame != nullptr)
      m_ssdFrame->setBlurLive(true);
    setFadeAlpha(m_fadeAlpha);
    syncDragStacking();
    setSceneParent(m_server->dragTree());
    setNodeEnabled(true);
    resetSurfaceClip();
    raiseToTop();
  }

  void View::syncDragStacking() {
    wlr_scene_node* drag = &m_server->dragTree()->node;
    if (placedPinned()) {
      wlr_scene_node_place_above(drag, &m_server->pinnedTree()->node);
      return;
    }
    const wlr_box box{layoutX(), layoutY(), presentedBox().width, presentedBox().height};
    const bool overFullscreen = std::ranges::any_of(m_server->outputs(), [&](const auto& output) {
      const wlr_box area = output->layoutBox();
      wlr_box overlap{};
      return output->fullscreenViewShowing() != nullptr && wlr_box_intersection(&overlap, &area, &box);
    });
    if (overFullscreen || (m_workspace != nullptr && m_workspace->floatingLayerRaised())) {
      wlr_scene_node_place_above(drag, &m_server->scratchpadManager()->raisedRoot()->node);
    } else {
      wlr_scene_node_place_above(drag, &m_server->overviewTree()->node);
    }
  }

  bool View::beginDragPhysics(double localX, double localY) {
    // Null while animations or physics are off, or when the program failed to compile: the window stays rigid.
    if (effectRegistry().deformationShader() == nullptr) {
      return false;
    }
    m_dragGrabX = localX;
    m_dragGrabY = localY;
    const std::optional<DragFit> fit = dragPhysicsFit();
    if (!fit) {
      return false;
    }
    m_dragBounds = fit->bounds;
    const auto& drag = animationSettings().windowsDrag;
    m_dragPhysics.begin(
        static_cast<float>(fit->bounds.width), static_cast<float>(fit->bounds.height), fit->grab[0], fit->grab[1],
        m_dragPhysics.active() ? m_dragPhysics.transitionId() : nextAnimationTransitionId(),
        DragPhysics::Tuning{
            .stiffness = static_cast<float>(drag.stiffness),
            .damping = static_cast<float>(drag.damping),
            .coupling = static_cast<float>(drag.coupling),
            .pointerResponse = static_cast<float>(drag.pointerResponse),
            .maxDisplacementPx = static_cast<float>(drag.maxDisplacementPx),
            .settleAfterPauseS = drag.settleAfterPauseS,
        }
    );
    return true;
  }

  void View::setDragPhysicsGrab(double localX, double localY) {
    m_dragGrabX = localX;
    m_dragGrabY = localY;
    fitDragPhysics(true);
  }

  void View::fitDragPhysics(bool grabMoved) {
    if (!m_dragPhysics.grabbed() && !m_dragPhysics.active()) {
      return;
    }
    const std::optional<DragFit> fit = dragPhysicsFit();
    if (!fit || (!grabMoved && wlr_box_equal(&fit->bounds, &m_dragBounds))) {
      return;
    }
    // The sheet spans the box the drag slot draws over, which follows presented resizes and decorations.
    m_dragBounds = fit->bounds;
    m_dragPhysics.resize(
        static_cast<float>(fit->bounds.width), static_cast<float>(fit->bounds.height), fit->grab[0], fit->grab[1]
    );
  }

  std::optional<View::DragFit> View::dragPhysicsFit() const {
    wlr_box bounds{};
    if (!wlr_scene_node_effect_bounds(&m_contentTree->node, &bounds)) {
      return std::nullopt;
    }
    // The bounds are content-tree-local; the grab is frame-local.
    const auto grab = DragPhysics::grabIn(
        static_cast<float>(bounds.x), static_cast<float>(bounds.y), static_cast<float>(bounds.width),
        static_cast<float>(bounds.height), m_dragGrabX - m_contentTree->node.x, m_dragGrabY - m_contentTree->node.y
    );
    return DragFit{.bounds = bounds, .grab = grab};
  }

  bool View::dragPhysicsOn(const Output* output) const {
    int x = 0;
    int y = 0;
    if (output == nullptr || !wlr_scene_node_coords(&m_contentTree->node, &x, &y)) {
      return false;
    }
    const int expand = dragPhysicsExpand();
    const wlr_box drawn{
        x + m_dragBounds.x - expand, y + m_dragBounds.y - expand, m_dragBounds.width + 2 * expand,
        m_dragBounds.height + 2 * expand
    };
    const wlr_box outputBox = output->layoutBox();
    wlr_box overlap{};
    return wlr_box_intersection(&overlap, &drawn, &outputBox);
  }

  int View::dragPhysicsExpand() const { return static_cast<int>(std::ceil(m_dragPhysics.displacementBound())) + 2; }

  void View::moveDragPhysics(double dx, double dy) {
    if (!m_dragPhysics.grabbed()) {
      return;
    }
    const bool wasActive = m_dragPhysics.active();
    m_dragPhysics.move(static_cast<float>(dx), static_cast<float>(dy));
    if (m_dragPhysics.active()) {
      if (!wasActive) {
        // Integration starts at the motion that wakes the sheet.
        m_dragPhysicsMsec = static_cast<double>(m_server->animationLoop().clockMsec());
      }
      scheduleFrame();
    }
  }

  void View::endDragPhysics() { m_dragPhysics.release(); }

  void View::restoreHomePresentation() {
    // The drag derived its own presented size and crop; drop them so the
    // resting presentation below is re-applied through a real reconfigure.
    resetPresentedSurface();
    fadeDragOpacity(1.0);
    m_decoration.setBlurLive(false);
    if (m_ssdFrame != nullptr)
      m_ssdFrame->setBlurLive(false);
    setFadeAlpha(m_fadeAlpha);
    wlr_scene_node_place_above(&m_server->dragTree()->node, &m_server->overviewTree()->node);
    if (ScratchpadManager* scratchpad = m_server->scratchpadManager();
        scratchpad != nullptr && scratchpad->contains(this)) {
      scratchpad->restorePresentation(this);
      return;
    }
    if (placedPinned()) {
      restorePinnedSceneParent();
      if (m_workspace != nullptr) {
        m_workspace->syncViewPresentation(this);
      }
      return;
    }

    setSceneParent(homeTree());
    if (m_workspace == nullptr) {
      setNodeEnabled(m_onActiveWorkspace);
      return;
    }
    setNodeEnabled(m_onActiveWorkspace);
    m_workspace->restackFloatingViews();
    if (mapped()) {
      m_workspace->syncViewPresentation(this);
    }
  }

  void View::beginResizeAnimation(int width, int height, bool allowFullscreen) {
    const Overview* overview = m_server->overview();
    const bool presentedInOverview = overview != nullptr && overview->active() && m_workspace != nullptr;
    const ScratchpadManager* scratchpad = m_server->scratchpadManager();
    const bool presentedInScratchpad = scratchpad != nullptr && scratchpad->contains(this);
    if (!mapped()
        || (!m_onActiveWorkspace && !presentedInOverview)
        || (m_workspace == nullptr && !presentedInScratchpad && !allowFullscreen)
        || (!allowFullscreen && (scheduledFullscreen() || currentFullscreen()))
        || width <= 0
        || height <= 0) {
      return;
    }
    // Nothing presented yet (first map): the fade-in covers the appear.
    if (m_presentation.width() <= 0 || m_presentation.height() <= 0) {
      return;
    }
    if (sizeGrabTracksPointer()
        || (!m_presentation.animating() && width == m_presentation.width() && height == m_presentation.height())) {
      return;
    }
    if (m_presentation.targeting(width, height)) {
      return;
    }
    const auto& animation = animationSettings();
    const auto& resize = animation.windowsResize;
    if (!animation.enabled || !resize.enabled) {
      m_presentation.setSize(width, height);
      m_presentation.snapTo(width, height);
      applyPresentedSize();
      return;
    }
    m_presentation.animateTo(width, height, resize.durationMs, resize.curve);
    scheduleFrame();
  }

  void View::setPosition(int x, int y) {
    setLayoutTarget(x, y);
    setScenePosition(x, y);
  }

  void View::snapPosition(int x, int y) { setPosition(x, y); }

  bool View::liftable() const {
    const Cursor* cursor = m_server->cursor();
    return mapped()
        && shown()
        && !attached()
        && (layoutFullscreen() || (floating() && !maximizedToEdges() && !floatingMaximized()))
        && (cursor == nullptr || !cursor->isDraggingView(this));
  }

  void View::setLift(int pixels) {
    if (attached() || std::lround(m_lift.target()) == pixels) {
      return;
    }
    if (animationSettings().enabled && !appearanceSettings().reduceMotion && shown()) {
      m_lift.steerSpring(pixels, motionSpring(Tokens::springMove));
      scheduleFrame();
    } else {
      m_lift.snap(pixels);
      applyLift();
    }
  }

  void View::moveLift() {
    const int shift = static_cast<int>(std::lround(m_lift.current()));
    if (shift == m_liftShift || m_sceneTree == nullptr) {
      return;
    }
    const int x = m_sceneTree->node.x;
    const int y = m_sceneTree->node.y + m_liftShift - shift;
    m_liftShift = shift;
    // The case is not as wide as the screen: beside it, a lifted fullscreen window's surround goes on.
    m_presentation.setBackdropBelow(shift);
    wlr_scene_node_set_position(&m_sceneTree->node, x, y);
    m_decoration.setShadowPosition(x, y);
  }

  void View::applyLift() {
    const int before = m_liftShift;
    moveLift();
    if (m_liftShift == before) {
      return;
    }
    syncOwnedPresentation();
    if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
      overview->onViewPresentationChanged(this);
    }
  }

  void View::dropLift() {
    m_lift.snap(0);
    moveLift();
  }

  int View::adoptLift() {
    const int shift = m_liftShift;
    m_lift.snap(0);
    if (shift != 0) {
      const int x = layoutX();
      const int y = layoutY() - shift;
      m_liftShift = 0;
      m_presentation.setBackdropBelow(0);
      setPosition(x, y);
    }
    return shift;
  }

  void View::setLayoutTarget(int x, int y) {
    const bool changed = layoutTargetX() != x || layoutTargetY() != y;
    m_posX.snap(x);
    m_posY.snap(y);
    m_positioned = true;
    if (mapped() && !tiled() && changed) {
      m_server->scheduleIpcWindowsEvent();
    }
  }

  void View::presentTiledBox(const wlr_box& box) {
    m_presentedTiledBox = box;
    presentBox(box);
  }

  void View::placePresentedBox(const wlr_box& box) {
    const wlr_box presented = openingInsetBox(box);
    setScenePosition(presented.x, presented.y);
    m_presentation.setSize(presented.width, presented.height);
  }

  void View::presentBox(const wlr_box& box) {
    if ((tiledOpeningActive() || fullscreenOpeningActive()) && m_presentation.animating()) {
      // windows_in owns lifecycle composition. A resize tween started by the admitting arrange would otherwise win
      // shader selection and apply a second windows_move over the workspace-owned logical presentation.
      m_presentation.snapTo(m_presentation.width(), m_presentation.height());
    }
    placePresentedBox(box);
    applyPresentedSize();
    if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
      releaseHeldFrame();
      overview->onViewPresentationChanged(this);
    }
    syncAnimationEffects();
  }

  void View::deferTiledOpening() {
    if (!transitionLifecycle(LifecycleEvent::DeferOpening)) {
      return;
    }
    m_fade.snap(0.0);
    setFadeAlpha(0.0F);
    syncAnimationEffects();
  }

  void View::resumeTiledOpening() {
    if (!transitionLifecycle(LifecycleEvent::ResumeOpening)) {
      return;
    }
    startOpenAnimation(std::exchange(m_launchIconBox, std::nullopt));
    setNodeEnabled(m_onActiveWorkspace);
    syncAnimationEffects();
  }

  void View::slideTiledOpening() {
    if (!transitionLifecycle(LifecycleEvent::ResumeOpening)) {
      return;
    }
    m_launchIconBox.reset();
    m_customFade = false;
    m_openingScale = 1.0;
    m_openingSlide = 0;
    m_openingFrom.reset();
    m_fade.snap(1.0);
    setFadeAlpha(1.0F);
    settleFocusChrome();
    setNodeEnabled(m_onActiveWorkspace);
    syncAnimationEffects();
  }

  void View::growFloatingOpen(std::optional<wlr_box> icon, double scale) {
    if (m_presentation.width() <= 0 || m_presentation.height() <= 0) {
      return;
    }
    const auto& open = animationSettings().windowsIn;
    const int targetW = m_presentation.width();
    const int targetH = m_presentation.height();
    const int targetX = layoutX();
    const int targetY = layoutY();
    // Launched from an icon (rulebook P15): grow from the icon's box; else scale up from its own centre.
    const int startW = icon ? icon->width : std::max(1, static_cast<int>(targetW * scale));
    const int startH = icon ? icon->height : std::max(1, static_cast<int>(targetH * scale));
    const int startX = icon ? icon->x : targetX + (targetW - startW) / 2;
    const int startY = icon ? icon->y : targetY + (targetH - startH) / 2;

    m_presentation.setSize(startW, startH);
    m_presentation.animateTo(targetW, targetH, open.durationMs, open.curve);
    setScenePosition(startX, startY);
    m_posX.snap(startX);
    m_posY.snap(startY);
    m_posX.retarget(targetX, open.durationMs, open.curve);
    m_posY.retarget(targetY, open.durationMs, open.curve);
  }

  void View::startOpenAnimation(std::optional<wlr_box> from) {
    const auto& animation = animationSettings();
    const auto& open = animation.windowsIn;
    m_customFade =
        animation.enabled && open.enabled && effectRegistry().animationEffect(AnimationEvent::WindowsIn) != nullptr;
    m_openingScale = 1.0;
    m_openingSlide = 0;
    m_openingFrom.reset();
    if (!animation.enabled
        || !open.enabled
        || (open.style == "none" && effectRegistry().animationEffect(AnimationEvent::WindowsIn) == nullptr)) {
      m_fade.snap(1.0);
      setFadeAlpha(1.0F);
    } else {
      m_fade.snap(0.0);
      m_fade.retarget(1.0, open.durationMs, open.curve);
      setFadeAlpha(0.0F);
      // Focus at map started a border transition; the fade-in covers it, so it ends now.
      settleFocusChrome();
      if (!m_customFade && (open.style == "popin" || open.style == "zoom")) {
        m_openingScale = std::clamp(open.style == "zoom" ? 0.5 : open.scale, 0.0, 1.0);
        m_openingFrom = from;
        // A floating window tweens its own box (the inset serves tiled and fullscreen): restore grows from the dock.
        if (from && !tiled() && !layoutFullscreen()) {
          growFloatingOpen(from, m_openingScale);
        }
      }
      scheduleFrame();
    }
  }

  void View::stopLayoutMotion() {
    m_layoutMotion = false;
    releaseHeldFrame();
    if (std::exchange(m_arriving, false)) {
      m_server->scheduleSuspensionSync();
    }
  }

  void View::beginLayoutMotion(float direction, MotionAnchor anchor, bool arrives) {
    // The motion owns the presented size from here; a size tween still running would overwrite it on its next tick.
    m_presentation.snapTo(m_presentation.width(), m_presentation.height());
    m_layoutPresentationHeld = false;
    m_layoutMotion = true;
    m_arriving = arrives;
    m_layoutMotionDirection = direction;
    m_layoutMotionAnchor = anchor;
  }

  void View::requestTiledSize(int width, int height) {
    const wlr_box content = committedContentBox();
    const wlr_surface* surface = rootSurface();
    m_tiledSizeRequest = TiledSizeRequest{
        .serial = configureSize(width, height),
        .width = width,
        .height = height,
        .base = {.width = content.width, .height = content.height},
        .baseBuffer = surface != nullptr
            ? ClientSize{.width = surface->current.width, .height = surface->current.height}
            : ClientSize{},
        // Mid-slide the geometry and the content can be apart, so an unanswered request passes its surface on. One that
        // outlived its slide has the wrong surface.
        .contentSurface = m_tiledSizeRequest && !m_layoutPresentationHeld ? m_tiledSizeRequest->contentSurface
                                                                          : contentCover(nullptr).surface,
    };
  }

  View::ContentCover View::contentCover(const wlr_surface* of) const {
    struct Search {
      const wlr_surface* root;
      const wlr_surface* of;
      wlr_box geometry;
      ContentCover found;
      long area = 0;
    } search{.root = rootSurface(), .of = of, .geometry = geometryBox(), .found = {}};
    if (search.root == nullptr) {
      return {};
    }
    wlr_surface_for_each_surface(
        rootSurface(),
        [](wlr_surface* surface, int sx, int sy, void* data) {
          auto& search = *static_cast<Search*>(data);
          if (surface == search.root || (search.of != nullptr && surface != search.of)) {
            return;
          }
          constexpr int kRoundingPx = 1;
          const wlr_box& geometry = search.geometry;
          const bool covers = sx <= geometry.x + kRoundingPx
              && sy <= geometry.y + kRoundingPx
              && sx + surface->current.width >= geometry.x + geometry.width - kRoundingPx
              && sy + surface->current.height >= geometry.y + geometry.height - kRoundingPx;
          const long area = static_cast<long>(surface->current.width) * surface->current.height;
          if (search.of != nullptr || (covers && area > search.area)) {
            search.found = {.surface = surface, .covers = covers};
            search.area = area;
          }
        },
        &search
    );
    return search.found;
  }

  void View::captureFrame(HeldFrame::Until until) {
    releaseHeldFrame();
    wlr_scene_node* surfaces = toplevelSurfaceTreeNode(m_contentTree, rootSurface());
    if (m_sceneTree == nullptr || surfaces == nullptr || surfaces->type != WLR_SCENE_NODE_TREE) {
      return;
    }
    wlr_scene_tree* tree = wlr_scene_tree_create(m_contentTree);
    if (tree == nullptr) {
      return;
    }
    // The copies carry the opacity last applied, which can lag the one their own share is taken from.
    applyEffectiveOpacity();
    const std::vector<wlr_scene_buffer*> copies =
        copyShownBuffers(wlr_scene_tree_from_node(surfaces), tree, m_server->dskSurfaces());
    if (copies.empty()) {
      wlr_scene_node_destroy(&tree->node);
      return;
    }
    if (m_effects.needsSurface()) {
      wlr_scene_node_copy_animations_for_snapshot(&tree->node, surfaces);
    }
    wlr_scene_node_place_above(&tree->node, surfaces);
    HeldFrame frame{
        .tree = tree,
        .buffers = {},
        .size = {.width = m_presentedBox.width, .height = m_presentedBox.height},
        .offsetX = surfaces->x,
        .offsetY = surfaces->y,
    };
    const float opacity = effectiveOpacity();
    for (wlr_scene_buffer* copy : copies) {
      frame.buffers.push_back({.node = copy, .opacity = opacity > 0.0F ? std::min(copy->opacity / opacity, 1.0F) : 1.0F});
    }
    m_heldFrame = std::move(frame);
    if (const wlr_box content = committedContentBox();
        content.width < m_presentedBox.width || content.height < m_presentedBox.height) {
      addHeldBackdrop();
    }
    setHeldUntil(until);
  }

  void View::addHeldBackdrop() {
    HeldFrame& frame = *m_heldFrame;
    if (frame.backdrop != nullptr) {
      return;
    }
    frame.backdrop = wlr_scene_rect_create(frame.tree, 0, 0, colorSettings().backdrop.data());
    if (frame.backdrop != nullptr) {
      wlr_scene_node_lower_to_bottom(&frame.backdrop->node);
    }
  }

  void View::setHeldUntil(HeldFrame::Until until) {
    HeldFrame& frame = *m_heldFrame;
    frame.until = until;
    switch (until) {
    case HeldFrame::Until::SlideStart:
    case HeldFrame::Until::SlideEnd:
      break;
    case HeldFrame::Until::Beside:
      if (wlr_scene_node* surfaces = toplevelSurfaceTreeNode(m_contentTree, rootSurface())) {
        wlr_scene_node_place_below(&frame.tree->node, surfaces);
      }
      addHeldBackdrop();
      break;
    case HeldFrame::Until::Redraw:
      addHeldBackdrop();
      break;
    }
    applyEffectiveOpacity();
    syncHeldFrame();
  }

  void View::revealRedraw() {
    const wlr_box content = committedContentBox();
    if (content.width < m_heldFrame->size.width || content.height < m_heldFrame->size.height) {
      setHeldUntil(HeldFrame::Until::Beside);
    } else {
      releaseHeldFrame();
    }
  }

  void View::syncHeldFrame() {
    if (!m_heldFrame) {
      return;
    }
    const HeldFrame& frame = *m_heldFrame;
    const int left = frame.offsetX + (m_layoutMotionAnchor.right ? m_presentedBox.width - frame.size.width : 0);
    const int top = frame.offsetY + (m_layoutMotionAnchor.bottom ? m_presentedBox.height - frame.size.height : 0);
    wlr_scene_node_set_position(&frame.tree->node, left, top);
    const wlr_box clip{-left, -top, m_presentedBox.width, m_presentedBox.height};
    wlr_box shown = clip;
    if (frame.until == HeldFrame::Until::Beside) {
      // Only the strip the redrawn content leaves free, so a translucent window never shows both.
      const wlr_box content = committedContentBox();
      if (content.height < clip.height) {
        shown.y += m_layoutMotionAnchor.bottom ? 0 : content.height;
        shown.height -= content.height;
      } else {
        shown.x += m_layoutMotionAnchor.right ? 0 : content.width;
        shown.width -= content.width;
      }
    }
    const bool visible = shown.width > 0 && shown.height > 0;
    wlr_scene_node_set_enabled(&frame.tree->node, visible);
    if (visible) {
      wlr_scene_tree_set_clip(frame.tree, &shown);
    }
    const int radius = surfaceRadius();
    const fx_corner_radii corners =
        titleBarHeight() > 0 ? corner_radii_new(0, 0, radius, radius) : corner_radii_all(radius);
    for (const HeldFrame::Buffer& buffer : frame.buffers) {
      const wlr_box cornerBox{
          clip.x - buffer.node->node.x, clip.y - buffer.node->node.y, clip.width, clip.height
      };
      wlr_scene_buffer_set_corner_radii(buffer.node, corners);
      wlr_scene_buffer_set_corner_box(buffer.node, radius > 0 ? &cornerBox : nullptr);
    }
    if (frame.backdrop != nullptr) {
      wlr_scene_node_set_position(&frame.backdrop->node, clip.x, clip.y);
      wlr_scene_rect_set_size(frame.backdrop, clip.width, clip.height);
      wlr_scene_rect_set_corner_radii(frame.backdrop, corners);
    }
  }

  void View::holdFrameForResize(const wlr_box& from, const wlr_box& to, bool waits) {
    const auto covers = [](const ClientSize& size, const wlr_box& box) {
      return size.width >= box.width && size.height >= box.height;
    };
    const Overview* overview = m_server->overview();
    // While windows_in runs the surfaces show scaled into its inset, which is no frame at the box's size.
    if (!mapped()
        || presentationSuppressed()
        || !m_onActiveWorkspace
        || tiledOpeningActive()
        || (overview != nullptr && overview->active())) {
      releaseHeldFrame();
      return;
    }
    const ClientSize held =
        m_heldFrame ? m_heldFrame->size : ClientSize{.width = from.width, .height = from.height};
    const HeldFrame::Until until = covers(held, from) && covers(held, to) ? HeldFrame::Until::SlideEnd
        : waits                                                           ? HeldFrame::Until::SlideStart
                                                                          : HeldFrame::Until::Redraw;
    if (!m_heldFrame) {
      captureFrame(until);
    } else if (m_heldFrame->until != HeldFrame::Until::Beside) {
      // The held frame is what the screen shows; the live surfaces may already hold another size.
      setHeldUntil(until);
    }
  }

  void View::startResizeSlide() {
    if (!m_heldFrame || m_heldFrame->until != HeldFrame::Until::SlideStart) {
      return;
    }
    if (tiledSizeRequestPending()) {
      setHeldUntil(HeldFrame::Until::Redraw);
    } else {
      revealRedraw();
    }
  }

  void View::handOverHeldFrame(const wlr_box& box, const wlr_box& target) {
    constexpr int kAtRestPx = 2;
    if (m_heldFrame
        && m_heldFrame->until == HeldFrame::Until::SlideEnd
        && !tiledSizeRequestPending()
        && std::abs(box.width - target.width) <= kAtRestPx
        && std::abs(box.height - target.height) <= kAtRestPx) {
      // A window at its minimum size overflows its tile, which shows its top-left part at rest.
      const wlr_box content = committedContentBox();
      m_layoutMotionAnchor.right = m_layoutMotionAnchor.right && content.width <= target.width;
      m_layoutMotionAnchor.bottom = m_layoutMotionAnchor.bottom && content.height <= target.height;
      releaseHeldFrame();
    }
  }

  void View::releaseHeldFrame() {
    if (!m_heldFrame) {
      return;
    }
    wlr_scene_node_destroy(&m_heldFrame->tree->node);
    m_heldFrame.reset();
    applyEffectiveOpacity();
  }

  void View::paceBehindHeldFrame(timespec* now) const {
    if (!m_heldFrame || suspended()) {
      return;
    }
    forEachSurface(
        [](wlr_surface* surface, int /*sx*/, int /*sy*/, void* data) {
          wlr_surface_send_frame_done(surface, static_cast<timespec*>(data));
        },
        now
    );
  }

  bool View::settleTiledSizeRequest() {
    if (!m_tiledSizeRequest) {
      return true;
    }
    const TiledSizeRequest& request = *m_tiledSizeRequest;
    if (!configureSettled(request.serial)) {
      return false;
    }
    const wlr_box content = committedContentBox();
    const bool exact = content.width == request.width && content.height == request.height;
    // A client may settle on a size of its own inside the request (cell-sized terminals, resize increments, rounding).
    const bool changed = content.width != request.base.width || content.height != request.base.height;
    // A new window geometry over the buffer drawn for the old size is not a redraw.
    const wlr_surface* surface = rootSurface();
    const bool unchanged = request.width == request.base.width && request.height == request.base.height;
    const bool redrawn = unchanged
        || surface == nullptr
        || surface->current.width != request.baseBuffer.width
        || surface->current.height != request.baseBuffer.height;
    if (!redrawn || (!exact && !changed)) {
      return false;
    }
    if (request.contentSurface != nullptr && !unchanged) {
      // The content's own surface can commit apart from the geometry, before or after it.
      const ContentCover cover = contentCover(request.contentSurface);
      if (cover.surface != nullptr && !cover.covers) {
        return false;
      }
    }
    m_tiledSizeRequest.reset();
    if (m_heldFrame && m_heldFrame->until == HeldFrame::Until::Redraw) {
      revealRedraw();
    }
    if (m_layoutPresentationHeld) {
      m_layoutPresentationHeld = false;
      resetPresentedSurface();
    }
    return true;
  }

  void View::completeLayoutMotion(const wlr_box& target) {
    if (!m_layoutMotion && !m_layoutPresentationHeld) {
      return;
    }
    stopLayoutMotion();
    m_layoutPresentationHeld = !settleTiledSizeRequest();
    presentTiledBox(target);
    if (!m_layoutPresentationHeld) {
      finishSizeAnimation();
    }
    syncAnimationEffects();
  }

  void View::finishTiledResize() {
    m_layoutMotionAnchor = {};
    m_layoutPresentationHeld = !settleTiledSizeRequest();
    if (!m_layoutPresentationHeld) {
      resetPresentedSurface();
    }
    syncOwnedPresentation();
  }

  void View::endLayoutMotion() {
    if (!m_layoutMotion && !m_layoutPresentationHeld) {
      return;
    }
    stopLayoutMotion();
    m_layoutPresentationHeld = false;
    m_layoutMotionAnchor = {};
    m_tiledSizeRequest.reset();
    if (tiledOpeningActive() && m_workspace != nullptr) {
      presentTiledBox(m_workspace->presentedTiledBox(this));
    } else {
      dropOpeningInset();
      finishSizeAnimation();
    }
    // Clears the windows_move effect on the frame the motion ends.
    syncAnimationEffects();
  }

  void View::animateFadeTo(float toAlpha, int durationMs, const AnimationCurve& curve) {
    m_customFade = m_inScratchpad && effectRegistry().animationEffect(AnimationEvent::Scratchpad) != nullptr;
    // A running fade keeps its speed, unless it drove something other than the alpha that shows.
    if (static_cast<float>(std::clamp(m_fade.current(), 0.0, 1.0)) != m_fadeAlpha) {
      m_fade.snap(m_fadeAlpha);
    }
    m_fade.retarget(toAlpha, durationMs, curve);
    scheduleFrame();
  }

  void View::setDragPosition(int x, int y, bool updateTarget) {
    if (updateTarget) {
      setPosition(x, y);
      return;
    }
    const bool changed = layoutX() != x || layoutY() != y;
    setScenePosition(x, y);
    if (mapped() && (!tiled() || m_server->cursor()->toplevelDragView() == this) && changed) {
      m_server->scheduleIpcWindowsEvent();
    }
  }

  void View::animateTo(int x, int y) {
    if (mapped() && !tiled() && (layoutTargetX() != x || layoutTargetY() != y)) {
      m_server->scheduleIpcWindowsEvent();
    }
    // First placement snaps: the node starts at the default (0,0) world origin, so animating would fly the window
    // across the layout on open. The fade-in covers the appear instead.
    const Overview* overview = m_server->overview();
    const bool presentedInOverview = overview != nullptr && overview->active() && m_workspace != nullptr;
    if (!mapped() || (!m_onActiveWorkspace && !presentedInOverview) || !m_positioned) {
      setPosition(x, y);
      return;
    }
    const int fromX = layoutX();
    const int fromY = layoutY();
    if (fromX == x && fromY == y) {
      m_posX.snap(x);
      m_posY.snap(y);
      return;
    }
    const auto& animation = animationSettings();
    const auto& move = animation.windowsMove;
    if (!animation.enabled || !move.enabled) {
      setPosition(x, y);
      return;
    }
    // Animate from wherever the node visually is, not from the last target. A running tween already sits there and
    // keeps its speed through the retarget.
    if (!m_posX.animating()) {
      m_posX.snap(fromX);
    }
    m_posX.retarget(x, move.durationMs, move.curve);
    if (!m_posY.animating()) {
      m_posY.snap(fromY);
    }
    m_posY.retarget(y, move.durationMs, move.curve);
    scheduleFrame();
  }

  void View::carryPosition(const SpringConfig& spring, double speedX, double speedY) {
    if (m_posX.animating() || m_posY.animating()) {
      m_posX.settleSpring(m_posX.target(), spring, speedX);
      m_posY.settleSpring(m_posY.target(), spring, speedY);
    }
  }

  void View::syncAnimationEffects(
      wlr_scene_tree* target, wlr_scene_node* border, wlr_scene_node* surface, const BorderEffectGate* gate,
      Output* cardOutput, float scale
  ) {
    const bool ownTrees = target == nullptr;
    if (ownTrees) {
      target = m_contentTree;
      if (m_decoration.borderTree() != nullptr) {
        border = &m_decoration.borderTree()->node;
      }
    }
    if (target == nullptr) {
      return;
    }
    if (!mapped()) {
      wlr_scene_node_clear_animations(&target->node);
      if (ownTrees) {
        m_dragSlotBound = false;
      }
      if (border != nullptr) {
        wlr_scene_node_clear_animations(border);
      }
      m_effects.detach();
      return;
    }
    if (m_posX.animating() || m_posY.animating() || m_presentation.animating()) {
      const auto& movement = m_posX.animating() ? m_posX : (m_posY.animating() ? m_posY : m_presentation.animation());
      bindAnimationEffect(&target->node, AnimationEvent::WindowsMove, movement);
    } else if (
        const AnimatedValue* motion =
            m_layoutMotion && m_workspace != nullptr ? m_workspace->layoutMotionValue() : nullptr;
        motion != nullptr
    ) {
      bindAnimationEffect(&target->node, AnimationEvent::WindowsMove, *motion, m_layoutMotionDirection);
    } else {
      bindAnimationEffect(&target->node, AnimationEvent::WindowsMove, m_presentation.animation());
    }
    // Only the view's own content tree deforms; overview cards stay rigid.
    if (ownTrees && m_dragPhysics.active()) {
      fx_animation_parameters parameters{};
      parameters.progress = 1.0F;
      parameters.linear_progress = 1.0F;
      parameters.direction = 1.0F;
      parameters.transition_id = m_dragPhysics.transitionId();
      parameters.expand = dragPhysicsExpand();
      if (fx_uniform* sheet =
              fx_parameters_add_uniform(&parameters, "andromeda_deformation", FX_UNIFORM_VEC2, DragPhysics::kPoints)) {
        const DragPhysics::Sheet displacement = m_dragPhysics.normalizedDisplacement();
        for (int i = 0; i < DragPhysics::kPoints; ++i) {
          sheet->floats[i * 2] = displacement[i][0];
          sheet->floats[i * 2 + 1] = displacement[i][1];
        }
      }
      wlr_scene_node_set_animation(&target->node, FX_SLOT_DRAG, effectRegistry().deformationShader(), &parameters);
      m_dragSlotBound = true;
    } else if (ownTrees && m_dragSlotBound) {
      wlr_scene_node_set_animation(&target->node, FX_SLOT_DRAG, nullptr, nullptr);
      m_dragSlotBound = false;
    }
    bindAnimationEffect(&target->node, AnimationEvent::DimUnfocused, m_focusDim);
    if (!m_inScratchpad && (scaleOnlyOpening() || (m_fade.animating() && fadeInPlace()))) {
      wlr_scene_node_set_animation(&target->node, static_cast<unsigned>(AnimationEvent::WindowsIn), nullptr, nullptr);
    } else {
      bindAnimationEffect(&target->node, m_inScratchpad ? AnimationEvent::Scratchpad : AnimationEvent::WindowsIn, m_fade);
    }
    wlr_scene_node_set_animation(
        &target->node, static_cast<unsigned>(m_inScratchpad ? AnimationEvent::WindowsIn : AnimationEvent::Scratchpad),
        nullptr, nullptr
    );
    bindAnimationEffect(border, AnimationEvent::Border, m_borderColorAnim, m_borderFocusedState ? 1.0F : -1.0F);
    // With none configured this costs one string check per slot and never reads the clock.
    const bool persistent = persistentEffects();
    if (ownTrees) {
      m_effectsAtRest = !persistent && !m_layoutMotion && !hasActiveAnimations();
    }
    if (persistent) {
      wlr_scene_node* captureSurface = nullptr;
      if (ownTrees && m_effects.needsSurface()) {
        surface = toplevelSurfaceTreeNode(m_contentTree, rootSurface());
        captureSurface =
            m_captureScene != nullptr ? toplevelSurfaceTreeNode(&m_captureScene->tree, rootSurface()) : nullptr;
      }
      const BorderEffectGate ownGate{
          .focused = m_borderFocusedState,
          .decorated = decorated(),
          .urgent = m_urgent,
          .fullscreen = scheduledFullscreen(),
      };
      Output* output = cardOutput != nullptr ? cardOutput : currentOutput();
      m_effects.apply({
          .surface = surface,
          .border = border,
          .captureSurface = captureSurface,
          .gate = gate != nullptr ? *gate : ownGate,
          .scale = scale,
          .seconds = m_effects.configured() && output != nullptr ? output->effectSeconds() : 0.0F,
#ifdef ANDROMEDA_TEST_IPC
          .clockAdvancing = !m_server->animationLoop().frozen(),
#endif
          .output = output,
          .outputBox = output != nullptr ? output->layoutBox() : wlr_box{},
      });
    }
  }

  bool View::persistentEffects() const { return m_effects.configured() || effectRegistry().active(); }

  bool View::tickAnimations(double nowMsec) {
    bool active = false;
    bool openingFinished = false;

    // Disable sibling size animations during a tiled resize, so they do not
    // trail the pointer while clients acknowledge successive configures.
    const Cursor* cursor = m_server->cursor();
    if (cursor != nullptr
        && cursor->isResizingWorkspace(m_workspace)
        && !tiledResizeWaitsForClient()
        && sizeAnimating()) {
      cancelSizeAnimation();
    }

    const bool movedX = m_posX.tick(nowMsec);
    const bool movedY = m_posY.tick(nowMsec);
    // A carried-speed spring settles on its own solver; stop it once no pixel can change.
    static_cast<void>(m_posX.finishSpringTail(1.0));
    static_cast<void>(m_posY.finishSpringTail(1.0));
    if (movedX || movedY) {
      const int cx = static_cast<int>(std::lround(m_posX.current()));
      const int cy = static_cast<int>(std::lround(m_posY.current()));
      setScenePosition(cx, cy);
      // Clips are derived from the node's current position; refresh them as the
      // node moves or partial-visibility trims land displaced.
      syncOwnedPresentation();
      if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
        overview->onViewPresentationChanged(this);
      }
      active = m_posX.animating() || m_posY.animating();
    }

    active = tickAside(nowMsec) || active;
    if (m_lift.tick(nowMsec)) {
      static_cast<void>(m_lift.finishSpringTail(1.0));
      applyLift();
      active = m_lift.animating() || active;
    }

    if (m_presentation.tick(nowMsec)) {
      applyPresentedSize();
      if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
        overview->onViewPresentationChanged(this);
      }
      if (sizeAnimating()) {
        active = true;
      } else if (cursor == nullptr || !cursor->isDraggingView(this)) {
        // A drag keeps the size it retargeted to: settling on committed
        // geometry here would snap the window back until the client acks.
        finishSizeAnimation();
      }
    }

    if (m_fade.tick(nowMsec)) {
      m_customFade = m_customFade
          && m_fade.animating()
          && effectRegistry().animationEffect(m_inScratchpad ? AnimationEvent::Scratchpad : AnimationEvent::WindowsIn)
              != nullptr;
      setFadeAlpha(openingAlpha(nowMsec));
      if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
        overview->onViewPresentationChanged(this);
      }
      // A fresh tiled opener owns its final slot while the fade runs. After a later admission, an already positioned
      // opener can instead receive intermediate logical boxes from windows_move. Popin/zoom applies its inset to either
      // box, and a custom shader stays composed over the lifecycle presentation.
      const bool finishingTiledOpen = mapped()
          && !m_inScratchpad
          && tiled()
          && !layoutFullscreen()
          && m_workspace != nullptr
          && m_workspace->layout().columnOf(this) >= 0
          && m_fade.target() > m_fade.from();
      // A fullscreen opener is presented inside the output box its layout assigned, which the arrange that follows
      // its map owns. Styles without an inset leave the node where that arrange put it.
      const bool insetFullscreenOpen =
          openingInsetPending() && mapped() && !m_inScratchpad && layoutFullscreen() && m_fade.target() > m_fade.from();
      if (insetFullscreenOpen) {
        if (fullscreenOpeningActive()) {
          presentBox(fullscreenLayoutBox());
        } else {
          dropOpeningInset();
          finishSizeAnimation();
        }
      } else if (finishingTiledOpen && !m_layoutMotion) {
        if (tiledOpeningActive()) {
          presentTiledBox(m_workspace->presentedTiledBox(this));
        } else {
          dropOpeningInset();
          finishSizeAnimation();
        }
      }
      active = active || m_fade.animating();
      openingFinished = mapped() && !m_inScratchpad && !m_fade.animating() && m_fade.target() > m_fade.from();
    }
    active = tickDragOpacity(nowMsec) || active;
    if (m_focusDim.tick(nowMsec)) {
      setFadeAlpha(m_fadeAlpha);
      active = active || m_focusDim.animating();
    }
    if (m_focusLevel.tick(nowMsec)) {
      static_cast<void>(m_focusLevel.finishSpringTail(255.0));
      applyFocusLevel();
      if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
        overview->onViewPresentationChanged(this);
      }
      active = active || m_focusLevel.animating();
    }
    if (m_peekFade.tick(nowMsec)) {
      setFadeAlpha(m_fadeAlpha);
      syncModalShade();
      if (!m_peekFade.animating()) {
        peekFadeSettled();
      }
      active = active || m_peekFade.animating();
    }
    if (m_modalShadeAlpha.tick(nowMsec)) {
      syncModalShade();
      active = active || m_modalShadeAlpha.animating();
    }

    if (m_borderColorAnim.tick(nowMsec)) {
      m_decoration.setBorderRawColor(m_borderColorAnim.current(), effectiveOpacity());
      active = active || m_borderColorAnim.animating();
    }
    if (m_dragPhysics.active() || m_dragPhysics.grabbed()) {
      if (effectRegistry().deformationShader() == nullptr) {
        // Without the program (physics turned off), the window stays rigid for the rest of the drag.
        m_dragPhysics = DragPhysics{};
      } else if (m_dragPhysics.active()) {
        fitDragPhysics(false);
        // The vblank a frame ticks from can precede the instant the sheet woke, so a step never runs backwards.
        const double elapsed = std::max(0.0, nowMsec - m_dragPhysicsMsec);
        m_dragPhysicsMsec = std::max(m_dragPhysicsMsec, nowMsec);
        // The stall guard compares against the output's refresh period; 0 when the output reports none.
        const Output* output = currentOutput();
        const int refreshMhz = output != nullptr ? output->wlr()->refresh : 0;
        const double cadenceS = refreshMhz > 0 ? 1000.0 / refreshMhz : 0.0;
        active = m_dragPhysics.tick(elapsed / 1000.0, cadenceS) || active;
      }
    }
    if (openingFinished) {
      releaseOpeningPresentation(true);
      active = hasActiveAnimations() || active;
    }
    // dsk_shape_v1 animations the client hands over move the shape glass between commits.
    const bool shapeGlass = shapeGlassState() != nullptr;
    if (shapeGlass && m_server->dskSurfaces()->tick(rootSurface(), nowMsec)) {
      updateShapeGlass();
    }
    m_decoration.tickShapeGlass(nowMsec);
    active = (shapeGlass ? shapeGlassAnimating() : m_decoration.shapeGlassAnimating()) || active;
    if (active || !m_effectsAtRest || persistentEffects()) {
      syncAnimationEffects();
    }
    if (!active && mapped() && m_xsurface != nullptr) {
      syncXwaylandConfigure();
    }
    return active;
  }

  bool View::animatesOn(const Output* output) const {
    // A dragged window's sheet draws on every output its box reaches.
    if (m_dragPhysics.active() && dragPhysicsOn(output)) {
      return true;
    }
    const Workspace* workspace = m_workspace;
    if (workspace != nullptr && workspace->group() != nullptr) {
      return workspace->group()->output() == output;
    }
    // Scratchpad views have no workspace; fall back to the output we are physically on.
    return currentOutput() == output;
  }

  bool View::hasActiveAnimations() const {
    return m_posX.animating()
        || m_posY.animating()
        || m_lift.animating()
        || sizeAnimating()
        || m_fade.animating()
        || m_asideProgress.animating()
        || m_borderColorAnim.animating()
        || m_focusDim.animating()
        || m_focusLevel.animating()
        || m_dragOpacity.animating()
        || m_peekFade.animating()
        || m_modalShadeAlpha.animating()
        || m_dragPhysics.active()
        || shapeGlassAnimating();
  }

  const DskSurfaceManager::State* View::shapeGlassState() const {
    const DskSurfaceManager* dsk = m_server->dskSurfaces();
    wlr_surface* surface = rootSurface();
    const DskSurfaceManager::State* state = dsk != nullptr && surface != nullptr ? dsk->state(surface) : nullptr;
    return state != nullptr && !state->shapes.empty() ? state : nullptr;
  }

  bool View::shapeGlassAnimating() const {
    if (m_decoration.shapeGlassAnimating()) {
      return true;
    }
    const DskSurfaceManager::State* state = shapeGlassState();
    if (state == nullptr) {
      return false;
    }
    // Loops never settle: they get frames only while the window shows (dsk_shape_v1.loop).
    const bool shows = presenceFacts().presence == Presence::Shown;
    return std::ranges::any_of(state->shapes, [shows](const SurfaceMotion* shape) {
      return shape->settling() || (shows && shape->looping());
    });
  }

  void View::updateShapeGlass() {
    const DskSurfaceManager::State* state = mapped() && m_toplevel != nullptr ? shapeGlassState() : nullptr;
    if (state == nullptr) {
      m_decoration.hideShapeGlass();
      return;
    }
    wlr_surface* surface = rootSurface();
    m_decoration.updateShapeGlass(
        wlr_scene_subsurface_tree_get_glass_tree(&m_contentTree->node),
        m_captureScene != nullptr ? wlr_scene_subsurface_tree_get_glass_tree(&m_captureScene->tree.node) : nullptr,
        surface, state, wlr_box{0, 0, surface->current.width, surface->current.height}
    );
    m_decoration.sendShapeInks(surface, *m_server->dskSurfaces());
  }

  wlr_box View::fullscreenArea() const {
    Output* output = nullptr;
    if (m_workspace != nullptr && m_workspace->group() != nullptr) {
      output = m_workspace->group()->output();
    }
    if (output == nullptr) {
      output = currentOutput();
    }
    wlr_output* wlrOutput = output != nullptr ? output->wlr() : m_server->preferredOutput();
    wlr_box fullArea{};
    wlr_output_layout_get_box(m_server->outputLayout(), wlrOutput, &fullArea);
    return fullArea;
  }

  CloseSnapshotId View::beginCloseAnimation() {
    const auto& animation = animationSettings();
    const bool held = tiled() && m_workspace != nullptr && animation.holdsClosedTile();
    if (!mapped()
        || presentationSuppressed()
        || !m_onActiveWorkspace
        || (!held && (!animation.enabled || !animation.windowsOut.enabled))
        || m_server->sessionLocked()
        || (m_server->overview() != nullptr && m_server->overview()->active())) {
      return kInvalidCloseSnapshot;
    }
    return captureSnapshot(held);
  }

  CloseSnapshotId View::captureHeldSnapshot() {
    if (!mapped()
        || presentationSuppressed()
        || !m_onActiveWorkspace
        || m_server->sessionLocked()
        || (m_server->overview() != nullptr && m_server->overview()->active())) {
      return kInvalidCloseSnapshot;
    }
    return captureSnapshot(true);
  }

  CloseSnapshotId View::captureSnapshot(bool held) {
    // A held frame hides the surfaces the snapshot copies.
    releaseHeldFrame();

    Output* output =
        m_workspace != nullptr && m_workspace->group() != nullptr ? m_workspace->group()->output() : currentOutput();
    if (output == nullptr) {
      return kInvalidCloseSnapshot;
    }

    // Under the output's clipped root, so a snapshot of a view straddling the shared edge stays contained while it
    // fades. Server::removeOutput purges this output's snapshots before the Output is destroyed. The tree remains at
    // the captured presented box in output-root coordinates; the buffers keep their offsets inside the content subtree.
    wlr_scene_tree* snap = wlr_scene_tree_create(output->viewRoot());
    if (snap == nullptr) {
      return kInvalidCloseSnapshot;
    }
    wlr_scene_node_set_position(&snap->node, m_presentedBox.x, m_presentedBox.y);
    const bool excluded = wlr_scene_node_capture_excluded(&m_contentTree->node);
    wlr_scene_node_set_capture_excluded(&snap->node, excluded);
    wlr_scene_tree* content = wlr_scene_tree_create(snap);
    if (content == nullptr) {
      wlr_scene_node_destroy(&snap->node);
      return kInvalidCloseSnapshot;
    }

    std::vector<BorderSnapshot> snapBorders;
    m_decoration.snapshotBorders(snap, m_borderColorAnim.current(), effectiveOpacity(), snapBorders);
    if (m_ssdFrame != nullptr && titleBarHeight() > 0)
      m_ssdFrame->snapshot(snap);

    // Copy client surfaces. Chrome snapshots already own their label buffers.
    struct CopyCtx {
      wlr_scene_tree* snap;
      ColorManager* colorManager;
      DskSurfaceManager* dsk;
      int rootX;
      int rootY;
      int buffersCopied;
      // The shown shape glass, copied just below the root surface's buffer as it lies in the live tree.
      wlr_surface* root;
      const ViewDecoration* decoration;
      wlr_scene_tree* glass;
      wlr_scene_node* contentNode;
    };
    CopyCtx ctx{
        content,
        m_server->colorManager(),
        m_server->dskSurfaces(),
        m_contentTree->node.x,
        m_contentTree->node.y,
        0,
        rootSurface(),
        &m_decoration,
        m_decoration.shapeGlassShown() ? wlr_scene_subsurface_tree_get_glass_tree(&m_contentTree->node) : nullptr,
        &m_contentTree->node,
    };
    wlr_scene_node_for_each_buffer(
        &m_contentTree->node,
        [](wlr_scene_buffer* src, int sx, int sy, void* data) {
          auto* c = static_cast<CopyCtx*>(data);
          if (src->buffer == nullptr || !src->node.enabled) {
            return;
          }
          wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(src);
          if (sceneSurface == nullptr) {
            return;
          }
          if (c->glass != nullptr && sceneSurface->surface == c->root) {
            if (wlr_scene_tree* glass = wlr_scene_tree_create(c->snap)) {
              // Content-local, as the buffer copies: the offset from the content tree.
              int gx = 0;
              int gy = 0;
              for (wlr_scene_node* node = &c->glass->node; node != c->contentNode; node = &node->parent->node) {
                gx += node->x;
                gy += node->y;
              }
              wlr_scene_node_set_position(&glass->node, gx, gy);
              wlr_scene_node_set_clip_region(&glass->node, wlr_scene_node_get_clip_region(&c->glass->node));
              c->decoration->copyShapeGlassInto(glass);
            }
            c->glass = nullptr;
          }
          wlr_scene_buffer* copy = wlr_scene_buffer_create(c->snap, src->buffer);
          if (copy == nullptr) {
            return;
          }
          wlr_scene_node_set_position(&copy->node, sx - c->rootX, sy - c->rootY);
          if (src->dst_width > 0 && src->dst_height > 0) {
            wlr_scene_buffer_set_dest_size(copy, src->dst_width, src->dst_height);
          }
          if (src->src_box.width > 0 && src->src_box.height > 0) {
            wlr_scene_buffer_set_source_box(copy, &src->src_box);
          }
          wlr_scene_buffer_set_fill_box(copy, &src->fill_box);
          wlr_scene_buffer_set_transform(copy, src->transform);
          wlr_scene_buffer_set_corner_radii(copy, src->corners);
          wlr_scene_buffer_set_corner_box(copy, &src->corner_box);
          wlr_scene_buffer_set_opacity(copy, src->opacity);
          wlr_scene_node_set_clip_region(&copy->node, wlr_scene_node_get_clip_region(&src->node));
          wlr_scene_buffer_copy_color(copy, src);
          if (c->colorManager != nullptr) {
            c->colorManager->applySurfaceDescriptionToBuffer(sceneSurface->surface, copy);
          }
          if (c->dsk != nullptr && c->dsk->secureTree(sceneSurface->surface)) {
            c->dsk->markSecureCopy(copy);
          }
          ++c->buffersCopied;
        },
        &ctx
    );

    if (ctx.buffersCopied == 0) {
      wlr_scene_node_destroy(&snap->node);
      return kInvalidCloseSnapshot;
    }

    makeInert(&snap->node);
    wlr_scene_node_copy_animations_for_snapshot(&snap->node, &m_contentTree->node);
    // Window and overlay effects live on the surface tree; the snapshot's content tree takes them over with time
    // frozen.
    if (m_effects.needsSurface()) {
      if (wlr_scene_node* surface = toplevelSurfaceTreeNode(m_contentTree, rootSurface())) {
        wlr_scene_node_copy_animations_for_snapshot(&content->node, surface);
      }
    }
    // A close snapshot owns its windows_out lifecycle. Keep a possible interrupted windows_in effect, but do not
    // freeze windows_move into the snapshot.
    wlr_scene_node_set_animation(&snap->node, static_cast<unsigned>(AnimationEvent::WindowsMove), nullptr, nullptr);
    const auto shadow = m_decoration.snapshotShadow(output->viewRoot(), &snap->node, m_decoration.shadowPooled());
    if (shadow.tree != nullptr) {
      wlr_scene_node_set_capture_excluded(&shadow.tree->node, excluded);
    }
    const CloseSnapshotId id = m_closeSnapshots.animate(
        output, snap, content, std::move(snapBorders), m_presentedBox,
        held ? std::optional{CloseStyle{.held = true}} : std::nullopt, shadow, titleBarHeight()
    );
    output->requestFrame();
    return id;
  }

  void View::setSurfaceTreeClip(const wlr_box* clip) {
    // Clip only the toplevel subsurface tree. Calling set_clip on the xdg root also stamps that clip onto popup
    // children (wrong coords → cut-off menus), and clearing clip on border/popup trees asserts when they have no
    // subsurface tree.
    if (wlr_scene_node* surfaceNode = toplevelSurfaceTreeNode(m_contentTree, rootSurface())) {
      wlr_scene_subsurface_tree_set_clip(surfaceNode, clip);
    } else if (clip == nullptr) {
      wlr_scene_subsurface_tree_set_clip(&m_contentTree->node, nullptr);
    }
    // Fullscreen policy can change the compositor multiplier even when the clip stays the same.
    applyEffectiveOpacity();
    syncXwaylandShape();
  }

  void View::resetSurfaceClip() {
    // Fullscreen must not keep a copied tile clip (that freezes usable-area size and leaves a bar-sized gap). Use
    // scheduled (not current): on leave, scheduled clears immediately while current lags until the client acks.
    const bool fullscreen = scheduledFullscreen();
    const wlr_box content = committedContentBox();
    trackPresentedSize(content.width, content.height);
    if (!fullscreen && !tiled()) {
      syncFloatingSurfaceClip();
      applyCornerRadius();
      updateBorderGeometry();
      return;
    }
    const wlr_box* clip = (!fullscreen && tiled()) ? &content : nullptr;
    setSurfaceTreeClip(clip);
    applyCornerRadius();
    updateBorderGeometry();
    updateBlur();
    updateShadow();
  }

  void View::applyFullscreenLayout(bool animate) {
    const wlr_box fullArea = fullscreenArea();
    if (fullArea.width <= 0 || fullArea.height <= 0) {
      return;
    }
    if (scheduledSize().width != fullArea.width || scheduledSize().height != fullArea.height) {
      configureSize(fullArea.width, fullArea.height);
    }
    if (fullscreenOpeningActive()) {
      // windows_in owns the node position and the presented size until the fade ends; the layout owns only the box
      // they are derived from.
      setLayoutTarget(fullArea.x, fullArea.y);
      placePresentedBox(fullArea);
    } else if (animate) {
      beginResizeAnimation(fullArea.width, fullArea.height, true);
      animateTo(fullArea.x, fullArea.y);
    } else if (!m_posX.animating() && !m_posY.animating()) {
      setPosition(fullArea.x, fullArea.y);
    }

    // Present at the node's absolute position: a workspace mid-slide offsets its
    // whole tree on either axis, and the local origin does not carry that.
    int lx = 0;
    int ly = 0;
    wlr_scene_node_coords(&m_sceneTree->node, &lx, &ly);
    const wlr_box target{
        lx,
        ly,
        fullArea.width,
        fullArea.height,
    };
    applyPresentation(target);
  }

  bool View::programsPresentedBuffers() const {
    return layoutPresentationOwned()
        || m_aside
        || sizeGrabActive()
        || m_floating.pendingSize()
        || (openingAnimationActive() && m_openingFloatingSize);
  }

  bool View::cropsPresentedSize() const {
    const Cursor* cursor = m_server->cursor();
    if (layoutFullscreen()
        || currentFullscreen()
        || tiledOpeningActive()
        || (cursor != nullptr && cursor->isDraggingView(this))) {
      return false;
    }
    return m_layoutMotion
        || m_layoutPresentationHeld
        || sizeGrabTracksPointer()
        || (m_floating.pendingSize() && m_floating.anchor() && !sizeAnimating());
  }

  wlr_box View::presentedSurfaceClip(const wlr_box& content) const {
    // The fullscreen offsets center a buffer that does not match the tile.
    const wlr_box& geometry = geometryBox();
    const wlr_box aside = m_aside ? asideBox(m_presentedTile.width, m_presentedTile.height) : wlr_box{};
    return {
        .x = geometry.x - m_presentation.offsetX() + aside.x,
        .y = geometry.y - m_presentation.offsetY() + aside.y,
        .width = content.width,
        .height = content.height,
    };
  }

  void View::refreshSubsurfaceCrop() {
    const bool held = m_layoutPresentationHeld;
    if (m_tiledSizeRequest && settleTiledSizeRequest() && held) {
      syncOwnedPresentation();
    }
    if (programsPresentedBuffers()) {
      applyPresentedCrop(m_presentedBox, presentedSurfaceClip(m_presentedBox));
    }
  }

  void View::applyPresentation(const wlr_box& target) {
    m_presentedTile = target;
    // Stay inside the tile while geometry lags configure (Electron often stays wide).
    const wlr_box aside = asideBox(target.width, target.height);
    const wlr_box content{
        .x = target.x + aside.x,
        .y = target.y + aside.y,
        .width = m_aside ? aside.width : presentedWidth(target),
        .height = m_aside ? aside.height : presentedHeight(target),
    };
    // A fullscreen window's centring and its black letterbox follow the presented box, not the tile: a window scaling
    // into or out of fullscreen carries its surround, and its content stays inside the box. The output's clipped root
    // scissors whatever hangs over a shared edge.
    updateFullscreenPresentation(content.width, content.height);
    if (m_aside && currentFullscreen()) {
      m_presentation.setBackdropBox(aside.x, aside.y, content.width, content.height);
    }
    m_presentedBox = content;
    trackPresentedSize(content.width, content.height);

    // Popup children stay unclipped in setSurfaceTreeClip so context menus can extend past the window edge.
    const wlr_box surfaceClip = presentedSurfaceClip(content);
    setSurfaceTreeClip(&surfaceClip);
    applyCornerRadius();
    if (programsPresentedBuffers()) {
      // The clip crops 1:1 in surface coordinates and caps the destination at the committed surface size, so it cannot
      // express an animated or interactive presented size. Program the buffer directly; the clip above keeps the buffer
      // node positioned at the visible box origin.
      applyPresentedCrop(content, surfaceClip);
    }
    syncHeldFrame();
    updateBorderGeometry(content.width, content.height);
    updateShadow();
    updateBlur(content.width, content.height);
    syncModalShade();
    layoutAttachments();
  }
} // namespace andromeda
