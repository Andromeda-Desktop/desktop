#include "core/log.h"
#include "core/session_state.h"
#include "model/activity_port.h"
#include "model/focus_port.h"
#include "model/model_context.h"
#include "model/model_events.h"
#include "model/overview_port.h"
#include "model/xwayland_port.h"
#include "output/output.h"
#include "output/screens.h"
#include "protocols/ipc_channel.h"
#include "scene/surface_shape.h"
#include "settings/session_settings.h"
#include "surface/client_protocols.h"
#include "surface/dsk_surface.h"
#include "view/floating.h"
#include "view/size_hints.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <optional>
#include <sys/syscall.h>
#include <unistd.h>

// Every branch between the xdg-shell and the X11 role of a View lives here.

namespace andromeda {

  wlr_surface* View::rootSurface() const {
    return m_toplevel != nullptr ? m_toplevel->base->surface : m_xsurface->surface;
  }

  const char* View::title() const { return m_toplevel != nullptr ? m_toplevel->title : m_xsurface->title; }

  const char* View::appId() const { return m_toplevel != nullptr ? m_toplevel->app_id : m_xsurface->class_; }

  bool View::scheduledFullscreen() const {
    return m_toplevel != nullptr ? m_toplevel->scheduled.fullscreen : m_xState.fullscreen;
  }

  bool View::currentFullscreen() const {
    return m_toplevel != nullptr ? m_toplevel->current.fullscreen : m_xState.fullscreen;
  }

  bool View::scheduledMaximized() const {
    return m_toplevel != nullptr ? m_toplevel->scheduled.maximized : m_xState.maximized;
  }

  bool View::currentMaximized() const {
    return m_toplevel != nullptr ? m_toplevel->current.maximized : m_xState.maximized;
  }

  bool View::scheduledActivated() const {
    return m_toplevel != nullptr ? m_toplevel->scheduled.activated : m_xState.activated;
  }

  bool View::acceptsKeyboardFocus() const {
    return m_xsurface == nullptr
        || (wlr_xwayland_surface_icccm_input_model(m_xsurface) != WLR_ICCCM_INPUT_MODEL_NONE
            && !passiveXwaylandUtility());
  }

  bool View::passiveXwaylandUtility() const {
    return m_xsurface != nullptr
        && m_xsurface->parent != nullptr
        && wlr_xwayland_surface_has_window_type(m_xsurface, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_UTILITY)
        && m_xsurface->hints != nullptr
        && (m_xsurface->hints->flags & XCB_ICCCM_WM_HINT_INPUT) != 0
        && m_xsurface->hints->input == 0;
  }

  void View::setActivatedState(bool activated) {
    if (m_toplevel != nullptr) {
      wlr_xdg_toplevel_set_activated(m_toplevel, activated);
      transitionConfigure(ConfigureEvent::Scheduled);
      return;
    }
    m_xState.activated = activated;
    if (activated) {
      // An ignored WM_CHANGE_STATE request can leave Wine waiting for a WM_STATE reply even though wlroots never
      // marked the surface minimized. Reassert NormalState on activation so the client can complete its restore.
      wlr_xwayland_surface_set_minimized(m_xsurface, false);
    }
    m_model.ports.xwayland->activateSurface(m_xsurface, activated);
  }

  void View::reclaimXwaylandFocus() {
    if (m_xsurface != nullptr) {
      m_model.ports.xwayland->activateSurface(m_xsurface, true);
    }
  }

  void View::setSuspendedState(bool suspended) {
    // X11 has no such state: minimizing would tell the client it was iconified, which is not what a hidden window is.
    // An xdg client bound below version 6 never sees it either, so it keeps the background frame callbacks instead.
    if (m_toplevel == nullptr
        || !m_toplevel->base->initialized
        || wl_resource_get_version(m_toplevel->resource) < XDG_TOPLEVEL_STATE_SUSPENDED_SINCE_VERSION
        || m_toplevel->scheduled.suspended == suspended) {
      return;
    }
    wlr_xdg_toplevel_set_suspended(m_toplevel, suspended);
    transitionConfigure(ConfigureEvent::Scheduled);
  }

  void View::setAgentWorks(bool works) {
    if (m_agentWorks != works) {
      m_agentWorks = works;
      m_model.ports.activity->scheduleSuspensionSync();
    }
  }

  bool View::suspended() const { return m_toplevel != nullptr && m_toplevel->scheduled.suspended; }

  bool View::presented() const {
    if (m_sceneTree == nullptr) {
      return false;
    }
    int x = 0;
    int y = 0;
    return wlr_scene_node_coords(&m_sceneTree->node, &x, &y);
  }

  bool View::culledOnScene() const {
    // An output that powers on joins the scene only with its commit; until then its windows are not placed, not culled.
    return everyOutputUnder([](const Output& output) { return output.wlr()->enabled; })
        && !drawsOnOutput(&m_contentTree->node);
  }

  bool View::outputsOff() const {
    return everyOutputUnder([](const Output& output) { return output.dpmsOff(); });
  }

  bool View::everyOutputUnder(bool (*holds)(const Output&)) const {
    const ClientSize size = currentSize();
    const wlr_box box{.x = layoutX(), .y = layoutY(), .width = size.width, .height = size.height};
    bool onAny = false;
    for (const auto& output : m_model.screens.all()) {
      const wlr_box outputBox = output->layoutBox();
      wlr_box overlap{};
      if (!wlr_box_intersection(&overlap, &box, &outputBox)) {
        continue;
      }
      if (!holds(*output)) {
        return false;
      }
      onAny = true;
    }
    if (onAny) {
      return true;
    }
    const Output* output = currentOutput();
    return output != nullptr && holds(*output);
  }

  bool View::framePending() const {
    bool pending = false;
    forEachSurface(
        [](wlr_surface* surface, int /*sx*/, int /*sy*/, void* data) {
          if (!wl_list_empty(&surface->current.frame_callback_list)) {
            *static_cast<bool*>(data) = true;
          }
        },
        &pending
    );
    return pending;
  }

  void View::syncPresence() {
    // A tiled opener waits hidden only until the arrange that places it, so it is about to show, not hidden.
    if (m_lifecycle != Lifecycle::Mapped) {
      return;
    }
    const PresenceFacts facts = presenceOf(
        {.presented = presented(),
         .sessionLocked = m_model.session.locked(),
         .outputsOff = outputsOff(),
         .covered = culledOnScene() && !m_arriving,
         .drawnOffscreen = m_model.ports.activity->viewDrawnOffscreen(*this),
         .backgroundRender = backgroundRender()}
    );
    if (facts != m_presence) {
      m_presence = facts;
      m_model.ports.activity->scheduleQos();
    }
    if (wlr_surface* root = rootSurface(); root != nullptr && m_model.protocols.dskSurfaces != nullptr) {
      const bool moving =
          facts.presence == Presence::Shown && m_workspace != nullptr && m_workspace->switchTransitionActive();
      if (moving) {
        m_model.protocols.dskSurfaces->sendMoving(root, true);
      }
      m_model.protocols.dskSurfaces->sendPresenceTree(root, facts.presence);
      if (!moving) {
        m_model.protocols.dskSurfaces->sendMoving(root, false);
      }
    }
    setSuspendedState(!facts.drawsFrames);
  }

  void View::setFullscreenState(bool fullscreen) {
    // The IPC window listing reports the scheduled state.
    m_model.ports.events->windowsChanged();
    if (m_toplevel != nullptr) {
      wlr_xdg_toplevel_set_fullscreen(m_toplevel, fullscreen);
      transitionConfigure(ConfigureEvent::Scheduled);
    } else {
      m_xState.fullscreen = fullscreen;
      m_xFullscreenSize.reset();
      wlr_xwayland_surface_set_fullscreen(m_xsurface, fullscreen);
    }
    syncSsdFrame();
  }

  void View::setMaximizedState(bool maximized) {
    m_model.ports.events->windowsChanged();
    if (m_toplevel != nullptr) {
      wlr_xdg_toplevel_set_maximized(m_toplevel, maximized);
      transitionConfigure(ConfigureEvent::Scheduled);
    } else {
      m_xState.maximized = maximized;
      wlr_xwayland_surface_set_maximized(m_xsurface, maximized, maximized);
    }
    syncSsdFrame();
  }

  namespace {
    constexpr Logger kPingLog("view");
  } // namespace

  void View::ping() {
    // wlroots keeps one ping in flight per client and drops the rest, so a ping per input event costs nothing more.
    if (m_toplevel != nullptr) {
      wlr_xdg_surface_ping(m_toplevel->base);
    } else if (m_xsurface != nullptr && m_model.ports.xwayland->supportsPing(m_xsurface)) {
      wlr_xwayland_surface_ping(m_xsurface);
    }
  }

  void View::setNotResponding(bool notResponding) {
    if (m_notResponding == notResponding) {
      return;
    }
    m_notResponding = notResponding;
    kPingLog.info("window {}", notResponding ? "not responding" : "responds again");
    m_model.ports.events->windowsChanged(false);
  }

  void View::requestClose() {
    ping();
    if (m_toplevel != nullptr) {
      wlr_xdg_toplevel_send_close(m_toplevel);
    } else {
      wlr_xwayland_surface_close(m_xsurface);
    }
  }

  std::expected<void, std::string> View::killClient() {
    if (m_xsurface != nullptr) {
      if (!m_model.ports.xwayland->killClient(m_xsurface)) {
        return std::unexpected("failed to kill X11 client");
      }
      return {};
    }
    // The pidfd from the client's socket names the process that connected; a pid read later may name another one.
    wlr_surface* surface = rootSurface();
    const int fd = surface != nullptr && surface->resource != nullptr
        ? fcntl(wl_client_get_fd(wl_resource_get_client(surface->resource)), F_DUPFD_CLOEXEC, 0)
        : -1;
    const std::optional<ipc::Peer> peer = fd >= 0 ? ipc::checkPeer(ipc::Fd(fd)) : std::nullopt;
    if (!peer || peer->pid <= 1 || peer->pid == getpid()) {
      return std::unexpected("window has no killable client process");
    }
    if (syscall(SYS_pidfd_send_signal, peer->pidfd.get(), SIGKILL, nullptr, 0) != 0) {
      return std::unexpected(std::string("failed to kill window process: ") + std::strerror(errno));
    }
    return {};
  }

  wlr_box View::geometryBox() const {
    if (m_toplevel != nullptr) {
      return m_toplevel->base->geometry;
    }
    const wlr_surface* surface = m_xsurface->surface;
    if (surface == nullptr) {
      return {};
    }
    return {
        .x = 0,
        .y = 0,
        .width = xToLayoutLength(surface->current.width),
        .height = xToLayoutLength(surface->current.height)
    };
  }

  SizeHints View::sizeHints() const {
    if (m_toplevel != nullptr) {
      return xdgSizeHints(m_toplevel);
    }
    SizeHints hints = x11SizeHints(m_xsurface->size_hints);
    hints.minWidth = std::max(1, xToLayoutLength(hints.minWidth));
    hints.minHeight = std::max(1, xToLayoutLength(hints.minHeight));
    hints.maxWidth = xToLayoutLength(hints.maxWidth);
    hints.maxHeight = xToLayoutLength(hints.maxHeight);
    return hints;
  }

  View::ClientSize View::scheduledSize() const {
    if (m_toplevel != nullptr) {
      return {.width = m_toplevel->scheduled.width, .height = m_toplevel->scheduled.height};
    }
    return m_xScheduled;
  }

  View::ClientSize View::currentSize() const {
    if (m_toplevel != nullptr) {
      return {.width = m_toplevel->current.width, .height = m_toplevel->current.height};
    }
    const wlr_surface* surface = m_xsurface->surface;
    if (surface == nullptr) {
      return {};
    }
    return {.width = xToLayoutLength(surface->current.width), .height = xToLayoutLength(surface->current.height)};
  }

  void View::forEachSurface(SurfaceIterator iterator, void* data) const {
    if (m_toplevel != nullptr) {
      wlr_xdg_surface_for_each_surface(m_toplevel->base, iterator, data);
    } else if (m_xsurface->surface != nullptr) {
      wlr_surface_for_each_surface(m_xsurface->surface, iterator, data);
    }
  }

  void View::forEachPopupSurface(SurfaceIterator iterator, void* data) const {
    if (m_toplevel != nullptr) {
      wlr_xdg_surface_for_each_popup_surface(m_toplevel->base, iterator, data);
    }
  }

  bool View::requestedFullscreen() const {
    return m_toplevel != nullptr ? m_toplevel->requested.fullscreen : m_xsurface->fullscreen;
  }

  bool View::requestedMaximized() const {
    if (m_toplevel != nullptr) {
      return m_toplevel->requested.maximized;
    }
    return m_xsurface->maximized_vert && m_xsurface->maximized_horz;
  }

  uint32_t View::configureSize(int width, int height) {
    m_ownFloatSize.reset();
    m_openingRequest.reset();
    if (m_toplevel != nullptr) {
      const uint32_t serial = wlr_xdg_toplevel_set_size(m_toplevel, width, height);
      transitionConfigure(ConfigureEvent::Scheduled);
      return serial;
    }
    sendXwaylandConfigure(width, height);
    return 0;
  }

  void View::adoptScheduledSize(int width, int height) {
    if (m_toplevel != nullptr) {
      m_toplevel->scheduled.width = width;
      m_toplevel->scheduled.height = height;
      transitionConfigure(ConfigureEvent::Scheduled);
      return;
    }
    // The X window already has this size, so there is nothing to send.
    m_xScheduled = {.width = width, .height = height};
    m_xConfigured.width = m_xsurface->width;
    m_xConfigured.height = m_xsurface->height;
  }

  bool View::transitionConfigure(ConfigureEvent event) {
    ConfigureFacts facts;
    if (m_toplevel != nullptr) {
      const wlr_xdg_surface* surface = m_toplevel->base;
      const ClientSize scheduled = scheduledSize();
      const ClientSize current = currentSize();
      const bool sizeLanded = (scheduled.width == 0 || scheduled.width == current.width)
          && (scheduled.height == 0 || scheduled.height == current.height);
      facts = {
          .queued = surface->configure_idle != nullptr,
          .acked = surface->current.configure_serial == surface->scheduled_serial,
          .excused = suspended() && sizeLanded,
      };
    }
    return applyConfigureEvent(m_configureState, event, facts, [this] { m_model.ports.events->settleInputCleared(); });
  }

  bool View::configureSettled(uint32_t serial) const {
    return m_toplevel == nullptr || serialSettled(m_toplevel->base->current.configure_serial, serial);
  }

  bool View::retireFloatingSizeRequest() {
    if (!m_floatingSizeConfigure) {
      return true;
    }
    const FloatingSizeConfigure& sent = *m_floatingSizeConfigure;
    const wlr_box content = committedContentBox();
    const uint32_t serial = m_toplevel != nullptr ? m_toplevel->base->current.configure_serial : 0;
    if (!sent.settled(serial, m_floating.pendingSize(), {content.width, content.height}, sizeGrabTracksPointer())) {
      return false;
    }
    const bool settled = m_floating.retireSizeRequestIfSettled(sent.serial);
    if (settled) {
      m_floatingSizeConfigure.reset();
      resetPresentedSurface();
    }
    return settled;
  }

  bool View::roleInitialized() const { return m_toplevel == nullptr || m_toplevel->base->initialized; }

  bool View::openingConfigurePending() const { return m_toplevel != nullptr && m_toplevel->base->initial_commit; }

  void View::reassertRoleState() {
    if (m_toplevel != nullptr) {
      wlr_xdg_surface_schedule_configure(m_toplevel->base);
      transitionConfigure(ConfigureEvent::Scheduled);
      return;
    }
    wlr_xwayland_surface_set_fullscreen(m_xsurface, m_xState.fullscreen);
    wlr_xwayland_surface_set_maximized(m_xsurface, m_xState.maximized, m_xState.maximized);
  }

  void View::setResizingState(bool resizing) {
    if (m_toplevel != nullptr) {
      wlr_xdg_toplevel_set_resizing(m_toplevel, resizing);
      transitionConfigure(ConfigureEvent::Scheduled);
    }
  }

  void View::setTiledState(uint32_t edges) {
    if (m_toplevel != nullptr) {
      wlr_xdg_toplevel_set_tiled(m_toplevel, edges);
      transitionConfigure(ConfigureEvent::Scheduled);
    }
  }

  bool View::shellParentRequested() const {
    return m_toplevel != nullptr ? m_toplevel->parent != nullptr : m_xsurface->parent != nullptr;
  }

  bool View::looksTiled() const {
    if (openingParented()) {
      return false;
    }
    if (m_xsurface != nullptr) {
      if (m_xsurface->modal) {
        return false;
      }
      for (const wlr_xwayland_net_wm_window_type type :
           {WLR_XWAYLAND_NET_WM_WINDOW_TYPE_DIALOG, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_SPLASH,
            WLR_XWAYLAND_NET_WM_WINDOW_TYPE_TOOLBAR, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_UTILITY}) {
        if (wlr_xwayland_surface_has_window_type(m_xsurface, type)) {
          return false;
        }
      }
    }
    // A fullscreen window fills the output whatever its size hints say. Wine pins a game window that does not match
    // the X monitor to a fixed size, which must not make it a floating dialog.
    if (requestedFullscreen()) {
      return true;
    }
    if (m_toplevel != nullptr) {
      const auto& state = m_toplevel->current;
      const bool fixedWidth = state.max_width > 0 && state.min_width == state.max_width;
      const bool fixedHeight = state.max_height > 0 && state.min_height == state.max_height;
      return !fixedWidth && !fixedHeight;
    }
    const xcb_size_hints_t* hints = m_xsurface->size_hints;
    if (hints == nullptr
        || (hints->flags & XCB_ICCCM_SIZE_HINT_P_MIN_SIZE) == 0
        || (hints->flags & XCB_ICCCM_SIZE_HINT_P_MAX_SIZE) == 0) {
      return true;
    }
    const bool fixedWidth = hints->max_width > 0 && hints->min_width == hints->max_width;
    const bool fixedHeight = hints->max_height > 0 && hints->min_height == hints->max_height;
    return !fixedWidth && !fixedHeight;
  }

  void View::sendXwaylandConfigure(int width, int height) {
    m_xScheduled = {.width = width, .height = height};
    syncXwaylandConfigure();
  }

  void View::syncXwaylandConfigure() {
    if (m_xsurface == nullptr || m_xsurface->surface == nullptr || m_contentTree == nullptr) {
      return;
    }
    if (m_deferXwaylandConfigure
        || (m_floatingSizeConfigure && m_floatingSizeConfigure->throttled && !m_xwaylandResizeConfigurePending)) {
      return;
    }
    m_xwaylandResizeConfigurePending = false;
    m_xNativeGame = m_model.ports.xwayland->gamesOnly() && (scheduledFullscreen() || m_xCoversOutput) && game();
    const XwaylandRegion region = xwaylandRegion();
    applyXwaylandScale(region.scale);
    // The frame's position is its place in layout coordinates: a workspace slide moves the workspace tree around it
    // and does not change it. Its own animated motion is not published frame by frame either, because X clients, games
    // in particular, react to every move; the last tick of the animation publishes where the window came to rest.
    int lx = region.toX(layoutX());
    int ly = region.toY(layoutY());
    // X11 geometry is 16-bit: coordinates are signed, sizes unsigned and nonzero.
    constexpr int kMinCoordinate = std::numeric_limits<int16_t>::min();
    constexpr int kMaxCoordinate = std::numeric_limits<int16_t>::max();
    constexpr int kMaxSize = std::numeric_limits<uint16_t>::max();
    lx = std::clamp(lx, kMinCoordinate, kMaxCoordinate);
    ly = std::clamp(ly, kMinCoordinate, kMaxCoordinate);
    const bool moving = m_posX.animating() || m_posY.animating() || m_layoutMotion || openingInsetActive();
    if (scheduledFullscreen()) {
      // Wine leaves fullscreen when the fullscreen size arrives with the pre-fullscreen position of a moving window.
      lx = std::clamp(region.toX(layoutTargetX()), kMinCoordinate, kMaxCoordinate);
      ly = std::clamp(region.toY(layoutTargetY()), kMinCoordinate, kMaxCoordinate);
    } else if (moving && m_xConfigured.x != INT_MIN) {
      lx = m_xConfigured.x;
      ly = m_xConfigured.y;
    }
    // An axis the compositor leaves to the client keeps the size the X window has. A fullscreen window that switched
    // to an emulated mode keeps that mode's size.
    ClientSize size{.width = m_xsurface->width, .height = m_xsurface->height};
    if (scheduledFullscreen() && m_xFullscreenSize && wlr_box_equal(&region.x, &m_xFullscreenRegion)) {
      size = *m_xFullscreenSize;
    } else {
      if (m_xScheduled.width > 0) {
        size.width = region.toXWidth(m_xScheduled.width);
      }
      if (m_xScheduled.height > 0) {
        size.height = region.toXHeight(m_xScheduled.height);
      }
    }
    const int width = std::clamp(size.width, 1, kMaxSize);
    const int height = std::clamp(size.height, 1, kMaxSize);
    if (lx == m_xConfigured.x
        && ly == m_xConfigured.y
        && width == m_xConfigured.width
        && height == m_xConfigured.height) {
      return;
    }
    m_xConfigured = {.x = lx, .y = ly, .width = width, .height = height};
    wlr_xwayland_surface_configure(
        m_xsurface, static_cast<int16_t>(lx), static_cast<int16_t>(ly), static_cast<uint16_t>(width),
        static_cast<uint16_t>(height)
    );
  }

  XwaylandRegion View::xwaylandRegion() const {
    const Output* output = currentOutput();
    const XwaylandPort& xwayland = *m_model.ports.xwayland;
    const XwaylandRegion region =
        xwayland.region(output != nullptr ? output->wlr() : nullptr, layoutX(), layoutY());
    return xwayland.gamesOnly() && !m_xNativeGame ? region.atLayoutSize() : region;
  }

  void View::applyXwaylandScale(double scale) {
    if (scale == m_xScale) {
      return;
    }
    m_xScale = scale;
    wlr_scene_subsurface_tree_set_scale(&m_contentTree->node, scale);
    if (m_captureScene != nullptr) {
      wlr_scene_subsurface_tree_set_scale(&m_captureScene->tree.node, scale);
    }
    syncXwaylandShape();
  }

  void View::syncXwaylandShape() {
    if (m_xsurface == nullptr || m_xsurface->surface == nullptr) {
      return;
    }
    wlr_surface* surface = m_xsurface->surface;
    const pixman_region32_t* shape = m_model.ports.xwayland->surfaceShape(surface);
    applySurfaceTreeShape(&m_contentTree->node, surface, shape);
    if (m_captureScene != nullptr) {
      applySurfaceTreeShape(&m_captureScene->tree.node, surface, shape);
    }
  }

  void View::onXwaylandShapeChanged(wl_listener* listener, void* data) {
    View* self = wl_container_of(listener, self, m_xShapeChanged); // NOLINT(modernize-use-auto)
    if (data != self->rootSurface()) {
      return;
    }
    self->syncXwaylandShape();
    self->m_presentation.setFullscreenOpaque(self->fullscreenOpaque());
    self->syncOverBlack();
    self->updateBlur();
    self->m_model.ports.overview->onViewPresentationChanged(self);
  }

  int View::xToLayoutLength(int length) const {
    return m_xScale == 1.0 ? length : static_cast<int>(std::lround(length / m_xScale));
  }

  void View::resyncXwaylandGeometry() {
    if (!mapped() || m_xsurface == nullptr) {
      return;
    }
    m_xConfigured.x = INT_MIN;
    syncXwaylandConfigure();
  }

  void View::onXwaylandRequestConfigure(wl_listener* listener, void* data) {
    View* self = wl_container_of(listener, self, m_xRequestConfigure);
    self->handleXwaylandRequestConfigure(static_cast<const wlr_xwayland_surface_configure_event*>(data));
  }

  void View::onXwaylandRequestActivate(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_xRequestActivate);
    self->handleXwaylandRequestActivate();
  }

  void View::onXwaylandSetHints(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_xSetHints);
    self->handleXwaylandSetHints();
  }

  void View::handleXwaylandRequestConfigure(const wlr_xwayland_surface_configure_event* event) {
    if (!mapped()) {
      // Before map the client owns its geometry; the opening configure at map replaces it.
      m_model.ports.xwayland->grantConfigureRequest(m_xsurface, event);
      return;
    }
    // A request may name one axis only; the other keeps the configured size.
    const bool widthRequested = (event->mask & XCB_CONFIG_WINDOW_WIDTH) != 0;
    const bool heightRequested = (event->mask & XCB_CONFIG_WINDOW_HEIGHT) != 0;
    const int width = widthRequested ? event->width : m_xConfigured.width;
    const int height = heightRequested ? event->height : m_xConfigured.height;
    if ((widthRequested || heightRequested) && m_model.ports.xwayland->gamesOnly()) {
      // A borderless game asks for the size of the display instead of for fullscreen.
      const Output* output = currentOutput();
      const wlr_box screen =
          m_model.ports.xwayland->region(output != nullptr ? output->wlr() : nullptr, layoutX(), layoutY()).x;
      m_xCoversOutput = width == screen.width && height == screen.height;
      m_xNativeGame = (scheduledFullscreen() || m_xCoversOutput) && game();
      applyXwaylandScale(xwaylandRegion().scale); // the size below is read at this scale
    }
    if (scheduledFullscreen() && (widthRequested || heightRequested)) {
      // A game that switches to an emulated RandR mode resizes its fullscreen window to that mode at the output origin.
      // Xwayland scales such a window up to the output through a viewport, but only while it is exactly that size.
      const XwaylandRegion region = xwaylandRegion();
      const int fullWidth = region.toXWidth(m_xScheduled.width);
      const int fullHeight = region.toXHeight(m_xScheduled.height);
      const int x = (event->mask & XCB_CONFIG_WINDOW_X) != 0 ? event->x : m_xConfigured.x;
      const int y = (event->mask & XCB_CONFIG_WINDOW_Y) != 0 ? event->y : m_xConfigured.y;
      const bool emulated = x == m_xConfigured.x
          && y == m_xConfigured.y
          && width > 0
          && height > 0
          && width <= fullWidth
          && height <= fullHeight
          && (width != fullWidth || height != fullHeight);
      m_xFullscreenSize = emulated ? std::optional<ClientSize>({.width = width, .height = height}) : std::nullopt;
      m_xFullscreenRegion = region.x;
    }
    if (!tiled()
        && !scheduledFullscreen()
        && !scheduledMaximized()
        && !maximizedToEdges()
        && !sizeGrabActive()
        && (widthRequested || heightRequested)
        && width > 0
        && height > 0
        && (width != m_xConfigured.width || height != m_xConfigured.height)) {
      // A floating window's size is the client's to choose; its position stays compositor-owned.
      const ClientSize before = scheduledSize();
      const ClientSize asked{.width = xToLayoutLength(width), .height = xToLayoutLength(height)};
      requestFloatingSize(asked.width, asked.height);
      // A request that names a position leaves the window where it is.
      if ((event->mask & (XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y)) == 0) {
        keepGrownFloatInside(before, asked, true);
      }
    }
    // ICCCM expects a ConfigureNotify in reply even when the request is denied.
    if (m_floatingSizeConfigure && m_floatingSizeConfigure->throttled) {
      wlr_xwayland_surface_configure(m_xsurface, m_xsurface->x, m_xsurface->y, m_xsurface->width, m_xsurface->height);
      return;
    }
    m_xConfigured.x = INT_MIN;
    syncXwaylandConfigure();
  }

  void View::handleXwaylandRequestActivate() {
    // Client-initiated activation follows the untrusted xdg-activation policy.
    if (m_activated) {
      setUrgent(false);
      return;
    }
    if (!mapped()) {
      deferActivation(false, m_model.session.activationContext());
      return;
    }
    if (resolvedRules().focusOnActivate.value_or(generalSettings().focusOnActivate)) {
      m_model.ports.focus->focusView(this, FocusReason::XdgActivation);
    } else {
      setUrgent(true);
    }
  }

  void View::handleXwaylandSetHints() {
    m_model.ports.focus->xwaylandHintsChanged(this);
    if (m_activated) {
      return;
    }
    // Removing WM_HINTS clears urgency as well.
    setUrgent(m_xsurface->hints != nullptr && xcb_icccm_wm_hints_get_urgency(m_xsurface->hints) != 0);
  }

} // namespace andromeda
