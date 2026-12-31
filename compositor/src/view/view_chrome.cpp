#include "core/tracy.h"
#include "design_tokens.h"
#include "layout/layout_mode.h"
#include "layout/scrolling.h"
#include "model/model_context.h"
#include "model/model_events.h"
#include "model/overview_port.h"
#include "model/pointer_port.h"
#include "output/output.h"
#include "scene/effect_registry.h"
#include "scene/surface_blur.h"
#include "settings/animation_settings.h"
#include "settings/appearance_settings.h"
#include "settings/ssd_frame_geometry.h"
#include "surface/background_effect.h"
#include "surface/client_protocols.h"
#include "surface/dsk_surface.h"
#include "view/view.h"
extern "C" {
#include <andromedafx/render/effect.h>
}
#include "chrome/ssd_frame.h"
#include "scene/tab_label_cache.h"
#include "view/size_hints.h"
#include "view/view_internal.h"

#include <algorithm>
// clang-format off
#include "wlr.h"
// clang-format on
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"

namespace andromeda {
  int View::titleBarHeight() const {
    if (!wantsTitleBar(titleBarModeFor(m_titleBarMode, m_workspace))
        || scheduledFullscreen()
        || (tiled() && m_workspace != nullptr && m_workspace->inTabGroup(this))) {
      return 0;
    }
    return windowTitleBarHeight();
  }

  TitleBarMode View::titleBarModeFor(std::optional<TitleBarMode> rule, const Workspace* workspace) {
    if (rule.has_value()) {
      return *rule;
    }
    const TitleBarMode global = appearanceSettings().titleBar.mode;
    if (global == TitleBarMode::Auto) {
      return workspace != nullptr && workspace->layoutMode() == LayoutMode::Floating ? TitleBarMode::On
                                                                                     : TitleBarMode::Off;
    }
    return global;
  }

  bool View::wantsTitleBar(TitleBarMode mode) const {
    if (mode == TitleBarMode::Off)
      return false;
    if (mode == TitleBarMode::Forced)
      return true;
    if (m_xsurface != nullptr)
      return m_xsurface->decorations == WLR_XWAYLAND_SURFACE_DECORATIONS_ALL;
    return m_xdgDecorationPreference.value_or(m_legacyDecorationPreference.value_or(mode == TitleBarMode::On));
  }

  void View::refreshTitleBar() {
    if (!mapped())
      return;
    updateBorderGeometry();
    applyCornerRadius();
    updateBlur();
    updateShadow();
    refitFloatingMaximized();
  }

  void View::setXdgDecorationPreference(std::optional<bool> serverSide) {
    if (m_xdgDecorationPreference == serverSide)
      return;
    m_xdgDecorationPreference = serverSide;
    refreshTitleBar();
  }

  void View::setLegacyDecorationPreference(std::optional<bool> serverSide) {
    if (m_legacyDecorationPreference == serverSide)
      return;
    m_legacyDecorationPreference = serverSide;
    refreshTitleBar();
  }

  void View::onSetDecorations(wl_listener* listener, void*) {
    View* self = wl_container_of(listener, self, m_setDecorations);
    self->handleSetDecorations();
  }

  void View::handleSetDecorations() { refreshTitleBar(); }

  std::optional<wlr_box> View::ssdButtonBox(TitleBarButton button) const {
    int x = 0;
    int y = 0;
    if (m_ssdFrame == nullptr || !wlr_scene_node_coords(&m_contentTree->node, &x, &y)) {
      return std::nullopt;
    }
    auto box = m_ssdFrame->buttonCell(button);
    if (box) {
      box->x += x;
      box->y += y;
    }
    return box;
  }

  std::unique_ptr<ViewChromeAttachment> View::makeStillTitleBar(wlr_scene_tree* parent, float scale) const {
    const int height = titleBarHeight();
    if (m_ssdFrame == nullptr || height <= 0 || currentFullscreen()) {
      return nullptr;
    }
    std::unique_ptr<ViewChromeAttachment> bar = m_ssdFrame->makePreview(parent);
    auto* frame = static_cast<SsdFrame*>(bar.get());
    frame->setSolid();
    frame->setFocusLevel(static_cast<float>(m_focusLevel.target()));
    const wlr_box content = committedContentBox();
    frame->layout({
        .contentWidth = content.width,
        .contentHeight = content.height,
        .borderInset = borderInset(),
        .cornerRadius = maximizedToEdges() ? 0 : decorationCornerRadius(),
        .titleBarHeight = height,
        .scale = scale,
    });
    return bar;
  }

  SsdFramePoint View::ssdFramePointAt(double lx, double ly) const {
    if (m_ssdFrame == nullptr)
      return {};
    int x = 0;
    int y = 0;
    if (!wlr_scene_node_coords(&m_contentTree->node, &x, &y))
      return {};
    return m_ssdFrame->pointAt(lx - x, ly - y);
  }

  void View::syncSsdFrame() {
    if (!mapped())
      return;
    const int previousHeight = m_ssdFrame != nullptr ? m_ssdFrame->titleBarHeight() : 0;
    if (previousHeight != titleBarHeight()) {
      if (m_workspace != nullptr)
        m_workspace->markArrange();
      m_model.ports.events->windowsChanged();
    }
    if ((titleBarHeight() > 0 || !tiled()) && m_ssdFrame == nullptr) {
      m_ssdFrame = std::make_unique<SsdFrame>(chromeParent(), TabLabelCache::shared(), m_sceneTree);
    }
    if (m_ssdFrame == nullptr)
      return;
    const SizeHints hints = sizeHints();
    const bool fixed = hints.maxWidth > 0
        && hints.maxWidth == hints.minWidth
        && hints.maxHeight > 0
        && hints.maxHeight == hints.minHeight;
    m_ssdFrame->setTitle(title() != nullptr ? title() : "");
    m_ssdFrame->setResizable(!tiled());
    m_ssdFrame->setMaximizeEnabled(!fixed);
    syncTitleBarButtons();
    m_ssdFrame->setMaximized(scheduledMaximized() || floatingMaximized());
    m_ssdFrame->setFocusLevel(static_cast<float>(m_focusLevel.current()));
    m_ssdFrame->setAlphas(chromeAlpha(), m_fadeAlpha * overlayOpacity());
    m_ssdFrame->setBlurOptions(blurOptions());
    m_ssdFrame->setBlurLive(m_model.ports.pointer->isDraggingView(this));
    const wlr_box content =
        m_presentedBox.width > 0 && m_presentedBox.height > 0 ? m_presentedBox : committedContentBox();
    layoutChromeAttachment(content.width, content.height);
    wlr_scene_node_raise_to_top(&m_attachmentTree->node);
  }

  void View::syncTitleBarButtons() {
    if (m_ssdFrame == nullptr)
      return;
    const std::vector<TitleBarButton>& configured =
        m_titleBarButtons ? *m_titleBarButtons : appearanceSettings().titleBar.buttons;
    const bool canMinimize = minimizable();
    std::array<TitleBarButton, kTitleBarButtonCount> shown{};
    size_t count = 0;
    for (const TitleBarButton button : configured) {
      if ((button != TitleBarButton::Minimize || canMinimize) && count < shown.size()) {
        shown[count++] = button;
      }
    }
    m_ssdFrame->setButtons(std::span(shown.data(), count));
  }

  bool View::decorated() const { return m_decoration.bordersVisible(); }

  int View::borderInset() const { return decorated() ? m_decoration.totalBorderWidth() : 0; }

  int View::surfaceRadius() const {
    return decorated() && !scheduledFullscreen() ? nestedRadius(m_decoration.cornerRadius(), borderInset()) : 0;
  }

  void View::setBorderFocused(bool focused) {
    const bool focusChanged = m_borderFocusedState != focused;
    m_borderFocusedState = focused;
    // A window that still fades in takes its focus look at once: a transition would outlast the fade by ~250 ms.
    const bool opening = m_fade.animating() && m_fade.target() > m_fade.from();

    const auto& animation = animationSettings();
    const double focusLevel = focused ? 1.0 : 0.0;
    const OverviewPort& overview = *m_model.ports.overview;
    const bool visible = shown() || (overview.active() && m_workspace != nullptr);
    // A window with no title bar, tab bar or dimming shadow looks the same at every level: its frames would be wasted.
    const bool levelShows = titleBarHeight() > 0 || m_chromeAttachment != nullptr || m_decoration.focusLevelShows();
    // A fade would draw a gliding Deck card's whole picture again on every frame.
    const bool stored = overview.inDeckCard(this);
    if (!mapped() || !animation.enabled || opening || !visible || !levelShows || stored) {
      m_focusLevel.snap(focusLevel);
    } else if (m_focusLevel.target() != focusLevel) {
      m_focusLevel.steerSpring(focusLevel, motionSpring(Tokens::springFade));
      scheduleFrame();
    }
    applyFocusLevel();

    const auto& dim = animation.dimUnfocused;
    if (focusChanged || !m_focusDimInitialized) {
      m_focusDimInitialized = true;
      const double target = focused || !mapped() || !animation.enabled || !dim.enabled ? 1.0 : 1.0 - dim.dim;
      if (mapped() && focusChanged && animation.enabled && dim.enabled) {
        m_focusDim.retarget(target, dim.durationMs, dim.curve);
        scheduleFrame();
      } else {
        m_focusDim.snap(target);
      }
      setFadeAlpha(m_fadeAlpha);
    }

    const ColorSettings::Border& colors = m_decoration.borderColors();
    const std::array<float, 4>& targetBase = focused ? colors.focused : colors.unfocused;

    // A window without a drawn border has nothing to fade, and an invisible transition would still keep frames coming.
    const auto& border = animation.border;
    const bool borderAnimates = mapped() && animation.enabled && border.enabled && borderInset() > 0 && !opening;
    if (borderAnimates && focusChanged) {
      m_borderColorAnim.retarget(targetBase, border.durationMs, border.curve);
      scheduleFrame();
    } else if (borderAnimates && m_borderColorAnim.animating()) {
      // A repeated request for the same focus state, such as the pointer crossing outputs before an output-focus action
      // refocuses, keeps the running transition; only a new color target redirects it.
      if (m_borderColorAnim.target() != targetBase) {
        m_borderColorAnim.retarget(targetBase, border.durationMs, border.curve);
        scheduleFrame();
      }
    } else {
      m_borderColorAnim.snap(targetBase);
      m_decoration.setBorderColor(focused, effectiveOpacity());
    }

    if (focusChanged && mapped()) {
      applyDynamicRules();
    }
  }

  void View::applyFocusLevel() {
    const auto level = static_cast<float>(m_focusLevel.current());
    m_decoration.setFocusLevel(level);
    if (m_chromeAttachment != nullptr) {
      m_chromeAttachment->setFocusLevel(level);
    }
    if (m_ssdFrame != nullptr) {
      m_ssdFrame->setFocusLevel(level);
    }
  }

  void View::settleFocusChrome() {
    if (!m_borderColorAnim.animating() && !m_focusDim.animating() && !m_focusLevel.animating()) {
      return;
    }
    m_borderColorAnim.snap(m_borderColorAnim.target());
    m_focusDim.snap(m_focusDim.target());
    m_focusLevel.snap(m_focusLevel.target());
    applyFocusLevel();
    setFadeAlpha(m_fadeAlpha);
    syncAnimationEffects();
  }

  void View::setUrgent(bool urgent) {
    if (m_urgent == urgent) {
      return;
    }
    m_urgent = urgent;
    announceUrgency();
    m_model.ports.events->windowsChanged();
  }

  bool View::wantsAttention() const {
    return m_urgent || std::ranges::any_of(m_attachments, [](const View* dialog) { return dialog->wantsAttention(); });
  }

  void View::announceUrgency() {
    View* root = placementRoot();
    if (Workspace* workspace = root->m_workspace) {
      workspace->updateUrgent();
      // A hidden tab can only ask for attention through its slot in the bar.
      workspace->tabs().memberChanged(root);
    }
  }

  View::ClientSize View::chromeContentSize() const {
    if (mapped() && m_presentation.width() > 0 && m_presentation.height() > 0) {
      return {.width = m_presentation.width(), .height = m_presentation.height()};
    }
    const wlr_box content = committedContentBox();
    return {.width = content.width, .height = content.height};
  }

  void View::applyCornerRadius() {
    // Every buffer under the toplevel's surface tree is rounded against one box, the window's content box, so the arc
    // lands on the window's corners whichever surface (main or subsurface) draws them. Popups are excluded: their
    // surface is its own root.
    const int radius = surfaceRadius();
    // Mapping briefly has no ring; that is not a transition to a square frame.
    if (m_cardFrame.has_value()
        && mapped()
        && (decorated() || scheduledFullscreen() || maximizedToEdges())
        && m_model.protocols.dskSurfaces != nullptr) {
      m_model.protocols.dskSurfaces->sendFrameRadius(rootSurface(), radius);
    }
    // Layout targets, resize animations, and pending floating restores can lead committed geometry. Round the
    // presented frame while the client redraws.
    const ClientSize size = chromeContentSize();
    struct Ctx {
      View* view;
      int radius;
      int contentWidth;
      int contentHeight;
      int treeX;
      int treeY;
    } ctx{
        this, radius, size.width, size.height, m_contentTree->node.x, m_contentTree->node.y,
    };
    wlr_scene_node_for_each_buffer(
        &m_contentTree->node,
        [](wlr_scene_buffer* buffer, int sx, int sy, void* data) {
          auto* ctx = static_cast<Ctx*>(data);
          wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
          if (sceneSurface == nullptr
              || wlr_surface_get_root_surface(sceneSurface->surface) != ctx->view->rootSurface()) {
            return;
          }

          // The iterator accumulates positions from the node it was handed, so subtracting the tree's own position
          // yields tree-local coordinates. The xdg scene helper places the surface tree at (-geometry.x, -geometry.y),
          // which puts the content box at the tree origin, and the corner box is node-relative.
          const wlr_box cornerBox{
              ctx->treeX - sx,
              ctx->treeY - sy,
              ctx->contentWidth,
              ctx->contentHeight,
          };
          // Always set, zeros included: a window that lost its radius must lose the box with it.
          wlr_scene_buffer_set_corner_radii(
              buffer,
              ctx->view->titleBarHeight() > 0 ? corner_radii_new(0, 0, ctx->radius, ctx->radius)
                                              : corner_radii_all(ctx->radius)
          );
          wlr_scene_buffer_set_corner_box(buffer, ctx->radius > 0 ? &cornerBox : nullptr);
        },
        &ctx
    );
  }

  void View::updateBlur() {
    const ClientSize size = chromeContentSize();
    updateBlur(size.width, size.height);
  }

  void View::updateBlur(int contentWidth, int contentHeight) {
    ANDROMEDA_ZONE("View::updateBlur");
    if (m_ssdFrame != nullptr)
      m_ssdFrame->setBlurOptions(blurOptions());
    updateShapeGlass();
    if (currentFullscreen() && fullscreenOpaque()) {
      m_decoration.hideBlur();
      return;
    }
    const wlr_box nodeBox{0, 0, contentWidth, contentHeight};
    const int radius = surfaceRadius();
    // Content and its backdrop share a square seam below the title bar.
    const fx_corner_radii corners =
        titleBarHeight() > 0 ? corner_radii_new(0, 0, radius, radius) : corner_radii_all(radius);
    const BackgroundEffectManager* effects = m_model.protocols.backgroundEffects.get();
    const pixman_region32_t* surfaceRegion =
        effects != nullptr && rootSurface() != nullptr ? effects->blurRegion(rootSurface()) : nullptr;
    // The region is surface-local; the xdg scene helper puts the surface at (-geometry.x, -geometry.y) in the tree.
    pixman_region32_t region;
    pixman_region32_init(&region);
    if (surfaceRegion != nullptr) {
      pixman_region32_copy(&region, surfaceRegion);
      pixman_region32_translate(&region, -geometryBox().x, -geometryBox().y);
    }
    // The same blur alpha setFadeAlpha gives: a window the overview or a peek fades out takes its glass with it, or the
    // next commit or title change would put its blurred backdrop back over the windows under it.
    m_decoration.updateBlur(
        m_contentTree, rootSurface(), nodeBox, geometryBox(), corners, nullptr,
        fadeInPlace() ? 1.0F : effectiveOpacity(), m_fadeAlpha * overlayOpacity(),
        surfaceRegion != nullptr ? &region : nullptr, m_cardFrame.has_value()
    );
    pixman_region32_fini(&region);
    // Only a client with a dsk surface draws its tint from the density; other windows keep theirs.
    const DskSurfaceManager* dsk = m_model.protocols.dskSurfaces.get();
    m_decoration.setDensityProbe(dsk != nullptr && rootSurface() != nullptr && dsk->state(rootSurface()) != nullptr);
  }

  int View::pollBackdrop() {
    const DskSurfaceManager* dsk = m_model.protocols.dskSurfaces.get();
    if (dsk == nullptr || rootSurface() == nullptr) {
      return 0;
    }
    const int recheckMs = m_decoration.pollDensity(rootSurface(), *dsk);
    // A density glide or an ink turn of the shape glass moves over a still window.
    if (m_decoration.shapeGlassAnimating()) {
      scheduleFrame();
    }
    return recheckMs;
  }

  void View::updateShadow() {
    // A maximized window's shadow shows only in the gap to the work-area edge, cut off there as a dark strip.
    if (scheduledFullscreen() || m_placement.fit != Fit::Free) {
      m_decoration.hideShadow();
      return;
    }
    // Shadows follow the presented frame through layout changes, animations, and pending floating restores.
    const ClientSize size = chromeContentSize();
    updateShadow(size.width, size.height);
  }

  void View::updateShadow(int contentWidth, int contentHeight) {
    ANDROMEDA_ZONE("View::updateShadow");
    const int borderTotal = borderInset();
    m_decoration.updateShadow(
        contentWidth, contentHeight, borderTotal, decorated() ? m_decoration.cornerRadius() : 0, titleBarHeight()
    );
    m_decoration.setShadowAnimationSource(&m_contentTree->node);
  }

  void View::showDecorations(bool enabled) {
    m_decoration.ensureBorders(m_contentTree);
    m_decoration.setBordersEnabled(enabled);
    updateBorderGeometry();
    applyCornerRadius();
    updateBlur();
    updateShadow();
  }

  void View::updateBorderGeometry() {
    const ClientSize size = chromeContentSize();
    updateBorderGeometry(size.width, size.height);
  }

  void View::updateBorderGeometry(int contentWidth, int contentHeight) {
    syncSsdFrame();
    m_decoration.updateBorderGeometry(contentWidth, contentHeight, titleBarHeight());
    layoutChromeAttachment(contentWidth, contentHeight);
  }

  void View::setChromeAttachment(std::unique_ptr<ViewChromeAttachment> attachment) {
    m_chromeAttachment = std::move(attachment);
    if (m_chromeAttachment == nullptr) {
      return;
    }
    m_chromeAttachment->setFocusLevel(static_cast<float>(m_focusLevel.current()));
    m_chromeAttachment->setAlpha(chromeAlpha());
    if (m_chromeContentWidth <= 0 || m_chromeContentHeight <= 0) {
      const wlr_box content = committedContentBox();
      layoutChromeAttachment(content.width, content.height);
    } else {
      layoutChromeAttachment(m_chromeContentWidth, m_chromeContentHeight);
    }
    // Chrome joins the frame after the attachment tree, which must stay on top.
    wlr_scene_node_raise_to_top(&m_attachmentTree->node);
  }

  void View::layoutChromeAttachment(int contentWidth, int contentHeight) {
    m_chromeContentWidth = contentWidth;
    m_chromeContentHeight = contentHeight;
    if (m_contentTree == nullptr) {
      return;
    }
    const Output* output = currentOutput();
    ViewChromeGeometry geometry{
        .contentX = 0,
        .contentY = 0,
        .contentWidth = contentWidth,
        .contentHeight = contentHeight,
        .borderInset = borderInset(),
        .cornerRadius = maximizedToEdges() ? 0 : decorationCornerRadius(),
        .titleBarHeight = titleBarHeight(),
        .scale = output != nullptr ? output->wlr()->scale : 1.0F,
        .suppressed = !mapped() || scheduledFullscreen() || currentFullscreen(),
    };
    if (m_ssdFrame != nullptr)
      m_ssdFrame->layout(geometry);
    geometry.suppressed = geometry.suppressed || maximizedToEdges();
    if (m_chromeAttachment != nullptr)
      m_chromeAttachment->layout(geometry);
    if (m_agentMark != nullptr)
      m_agentMark->layout(geometry, geometry.suppressed);
  }

  void View::setAgentMark(const std::optional<AgentMark::Look>& look) {
    if (!look || m_contentTree == nullptr || !mapped()) {
      m_agentMark.reset();
      return;
    }
    if (m_agentMark == nullptr) {
      m_agentMark = std::make_unique<AgentMark>(m_contentTree);
      m_agentMark->setAlpha(chromeAlpha());
      const ClientSize size = chromeContentSize();
      layoutChromeAttachment(size.width, size.height);
    }
    m_agentMark->setLook(*look);
  }

  void View::refreshConfigChrome() {
    syncSsdFrame();
    if (m_ssdFrame != nullptr)
      m_ssdFrame->reloadConfig();
    if (m_chromeAttachment != nullptr) {
      m_chromeAttachment->reloadConfig();
    }
    if (m_agentMark != nullptr) {
      m_agentMark->reload();
    }
    m_focusDimInitialized = false;
    // Temporary unfocus would consume pool selections during an unrelated reload.
    setBorderFocused(m_borderFocusedState);
    updateBorderGeometry();
    applyCornerRadius();
    applyDynamicRules();
    if (notifyAloneStateChanged() && m_workspace != nullptr) {
      m_workspace->markArrange();
    }
    updateShadow();
    reloadBackdropColor();
    syncOverBlack();
    syncModalShade();
  }
  const pixman_region32_t* View::clientBlurRegion(wlr_surface* surface) const {
    const BackgroundEffectManager* effects = m_model.protocols.backgroundEffects.get();
    return effects != nullptr ? effects->blurRegion(surface) : nullptr;
  }

} // namespace andromeda
