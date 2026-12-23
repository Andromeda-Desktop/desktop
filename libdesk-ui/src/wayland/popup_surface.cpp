#include "wayland/popup_surface.h"

#include "core/log.h"
#include "wayland/hyprland/focus_grab_service.h"
#include "wayland/hyprland/popup_grab_host.h"
#include "wayland/wayland_connection.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

#include <algorithm>
#include <cmath>
#include <utility>

static_assert(static_cast<std::uint32_t>(PopupAnchor::BottomRight) == XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT);
static_assert(static_cast<std::uint32_t>(PopupGravity::BottomRight) == XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT);
static_assert(PopupConstraint::SlideX == XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_X
              && PopupConstraint::SlideY == XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_Y
              && PopupConstraint::FlipX == XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_X
              && PopupConstraint::FlipY == XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_Y);

namespace {

  constexpr Logger kLog("wayland");

  const xdg_surface_listener kXdgSurfaceListener = {
      .configure = &PopupSurface::handleXdgSurfaceConfigure,
  };

  const xdg_popup_listener kPopupListener = {
      .configure = &PopupSurface::handlePopupConfigure,
      .popup_done = &PopupSurface::handlePopupDone,
      .repositioned = &PopupSurface::handlePopupRepositioned,
  };

  xdg_positioner* createPositioner(xdg_wm_base* wmBase, const PopupSurfaceConfig& config) {
    if (wmBase == nullptr) {
      return nullptr;
    }

    xdg_positioner* positioner = xdg_wm_base_create_positioner(wmBase);
    if (positioner == nullptr) {
      return nullptr;
    }

    xdg_positioner_set_size(
        positioner, static_cast<std::int32_t>(config.width), static_cast<std::int32_t>(config.height)
    );
    xdg_positioner_set_anchor_rect(positioner, config.anchorX, config.anchorY, config.anchorWidth, config.anchorHeight);
    xdg_positioner_set_anchor(positioner, static_cast<std::uint32_t>(config.anchor));
    xdg_positioner_set_gravity(positioner, static_cast<std::uint32_t>(config.gravity));
    xdg_positioner_set_constraint_adjustment(positioner, config.constraintAdjustment);
    xdg_positioner_set_offset(positioner, config.offsetX, config.offsetY);
    if (config.reactive && xdg_positioner_get_version(positioner) >= XDG_POSITIONER_SET_REACTIVE_SINCE_VERSION) {
      xdg_positioner_set_reactive(positioner);
    }
    return positioner;
  }

} // namespace

PopupSurface::PopupSurface(WaylandConnection& connection) : WaylandSurface(connection) {}

PopupSurface::~PopupSurface() {
  *m_alive = false;
  unenrollFromGrabHost();
  m_connection.unregisterSurface(m_surface);
  destroyRoleObjects();
}

void PopupSurface::wireGrab() {
  if (m_config.inert) {
    return;
  }
  // When a focus_grab host is active, xdg_popup_grab conflicts with it on
  // Hyprland (the compositor sends popup_done shortly after the focus_grab
  // commit, tearing this popup down). Enroll with the host instead so its
  // whitelist covers this popup, and skip xdg_popup_grab.
  PopupGrabHost* host = nullptr;
  if (auto* svc = m_connection.focusGrabService(); svc != nullptr) {
    host = svc->popupGrabHost();
  }
  if (host != nullptr && m_surface != nullptr) {
    host->registerPopupSurface(m_surface);
    m_grabHost = host;
    return;
  }
  if (m_config.grab && m_config.serial != 0 && m_connection.seat() != nullptr && m_popup != nullptr) {
    xdg_popup_grab(m_popup, m_connection.seat(), m_config.serial);
  }
}

void PopupSurface::unenrollFromGrabHost() {
  PopupGrabHost* enrolled = std::exchange(m_grabHost, nullptr);
  if (enrolled == nullptr) {
    return;
  }
  // A host drops its whitelist when it uninstalls itself, so only the host still installed needs telling; a
  // different host installed since never saw this surface.
  if (auto* svc = m_connection.focusGrabService(); svc != nullptr) {
    if (svc->popupGrabHost() == enrolled && m_surface != nullptr) {
      enrolled->unregisterPopupSurface(m_surface);
    }
  }
}

bool PopupSurface::initialize(const PopupParent& parent, PopupSurfaceConfig config) {
  const auto* waylandParent = dynamic_cast<const WaylandSurface*>(parent.surface);
  if (waylandParent == nullptr) {
    kLog.warn("popup skipped: parent is not a Wayland surface");
    return false;
  }
  if (config.inert) {
    // The compositor's scale for this surface arrives after the first frame, which shows at once.
    setPreferredScaleNumerator(static_cast<std::uint32_t>(std::lround(waylandParent->effectiveBufferScale() * 120.0F)));
  }
  wl_output* output = m_connection.wlOutput(parent.output);
  if (auto* layer = waylandParent->layerSurface(); layer != nullptr) {
    return initialize(layer, output, std::move(config));
  }
  return initializeAsChild(waylandParent->xdgSurface(), output, std::move(config));
}

bool PopupSurface::initialize(zwlr_layer_surface_v1* parentLayerSurface, wl_output* output, PopupSurfaceConfig config) {
  if (parentLayerSurface == nullptr || !m_connection.hasXdgShell()) {
    kLog.warn("context menu skipped: missing layer parent or xdg-shell");
    return false;
  }

  std::int32_t bufferScale = 1;
  if (const auto* wlOutput = m_connection.findOutputByWl(output); wlOutput != nullptr) {
    bufferScale = wlOutput->scale;
    setConfiguredScaleNumerator(
        wlOutput->configuredScaleNumerator > 0 ? static_cast<std::uint32_t>(wlOutput->configuredScaleNumerator) : 1U
    );
  }
  setBufferScale(bufferScale);

  if (!createWlSurface()) {
    return false;
  }

  m_connection.registerSurfaceOutput(m_surface, output);

  m_config = config;
  m_config.anchorWidth = std::max(m_config.anchorWidth, 1);
  m_config.anchorHeight = std::max(m_config.anchorHeight, 1);
  m_config.width = std::max(m_config.width, 1U);
  m_config.height = std::max(m_config.height, 1U);

  m_pendingWidth = m_config.width;
  m_pendingHeight = m_config.height;

  m_xdgSurface = xdg_wm_base_get_xdg_surface(m_connection.xdgWmBase(), m_surface);
  if (m_xdgSurface == nullptr) {
    destroySurface();
    return false;
  }
  xdg_surface_add_listener(m_xdgSurface, &kXdgSurfaceListener, this);

  xdg_positioner* positioner = createPositioner(m_connection.xdgWmBase(), m_config);
  if (positioner == nullptr) {
    destroyRoleObjects();
    destroySurface();
    return false;
  }

  m_popup = xdg_surface_get_popup(m_xdgSurface, nullptr, positioner);
  xdg_positioner_destroy(positioner);
  if (m_popup == nullptr) {
    destroyRoleObjects();
    destroySurface();
    return false;
  }

  xdg_popup_add_listener(m_popup, &kPopupListener, this);
  zwlr_layer_surface_v1_get_popup(parentLayerSurface, m_popup);

  wireGrab();

  // The roundtrip pumps the event queue, which can re-enter input dispatch and destroy
  // this popup mid-init (e.g. the owning menu closes on the same press that opened it).
  // Hold a liveness token so we never touch freed `this` once the roundtrip returns.
  auto alive = m_alive;
  const int roundtripResult = commitAndAwaitConfigure();
  if (!*alive) {
    return false;
  }
  if (roundtripResult < 0) {
    const wl_interface* iface = nullptr;
    std::uint32_t objectId = 0;
    const std::uint32_t code = wl_display_get_protocol_error(m_connection.display(), &iface, &objectId);
    kLog.warn("popup: initial roundtrip failed: {}#{} code {}", iface != nullptr ? iface->name : "?", objectId, code);
    unenrollFromGrabHost();
    destroyRoleObjects();
    destroySurface();
    return false;
  }

  setRunning(true);
  return true;
}

int PopupSurface::commitAndAwaitConfigure() {
  wl_display* display = m_connection.display();
  announceGlass(m_config.opening);
  if (!m_config.inert) {
    commitNative();
    // Flush before the roundtrip to ensure any pending destroy messages from a previous
    // popup are delivered to the compositor before we ask it to configure the new one.
    wl_display_flush(display);
    return wl_display_roundtrip(display);
  }
  wl_event_queue* queue = wl_display_create_queue(display);
  if (queue == nullptr) {
    return -1;
  }
  auto* const surface = reinterpret_cast<wl_proxy*>(m_xdgSurface);
  auto* const popup = reinterpret_cast<wl_proxy*>(m_popup);
  wl_proxy_set_queue(surface, queue);
  wl_proxy_set_queue(popup, queue);
  commitNative();
  int result = wl_display_roundtrip_queue(display, queue);
  if (result >= 0) {
    result = wl_display_dispatch_queue_pending(display, queue);
  }
  wl_proxy_set_queue(surface, nullptr);
  wl_proxy_set_queue(popup, nullptr);
  wl_event_queue_destroy(queue);
  return result;
}

void PopupSurface::setDismissedCallback(std::function<void()> callback) { m_dismissedCallback = std::move(callback); }

bool PopupSurface::resize(std::uint32_t width, std::uint32_t height, bool commit) {
  if (m_surface == nullptr || m_popup == nullptr) {
    return false;
  }

  width = std::max(width, 1U);
  height = std::max(height, 1U);
  if (m_config.width == width
      && m_config.height == height
      && Surface::width() == width
      && Surface::height() == height) {
    return true;
  }

  m_config.width = width;
  m_config.height = height;
  m_pendingWidth = width;
  m_pendingHeight = height;

  // Update our render target immediately so async menu hydration does not leave
  // the next frame clipped to the placeholder popup size while waiting for the
  // compositor's reposition configure.
  Surface::onConfigure(width, height);

  if (xdg_popup_get_version(m_popup) >= XDG_POPUP_REPOSITION_SINCE_VERSION) {
    xdg_positioner* positioner = createPositioner(m_connection.xdgWmBase(), m_config);
    if (positioner != nullptr) {
      xdg_popup_reposition(m_popup, positioner, ++m_repositionToken);
      xdg_positioner_destroy(positioner);
    }
  }

  if (commit) {
    commitNative();
    wl_display_flush(m_connection.display());
  }
  return true;
}

bool PopupSurface::repositionAnchor(const PopupSurfaceConfig& anchorConfig, bool commit) {
  if (m_popup == nullptr) {
    return false;
  }

  m_config.anchorX = anchorConfig.anchorX;
  m_config.anchorY = anchorConfig.anchorY;
  m_config.anchorWidth = std::max(anchorConfig.anchorWidth, 1);
  m_config.anchorHeight = std::max(anchorConfig.anchorHeight, 1);
  m_config.anchor = anchorConfig.anchor;
  m_config.gravity = anchorConfig.gravity;
  m_config.constraintAdjustment = anchorConfig.constraintAdjustment;
  m_config.offsetX = anchorConfig.offsetX;
  m_config.offsetY = anchorConfig.offsetY;

  if (xdg_popup_get_version(m_popup) >= XDG_POPUP_REPOSITION_SINCE_VERSION) {
    xdg_positioner* positioner = createPositioner(m_connection.xdgWmBase(), m_config);
    if (positioner != nullptr) {
      xdg_popup_reposition(m_popup, positioner, ++m_repositionToken);
      xdg_positioner_destroy(positioner);
    }
  }

  if (commit) {
    commitNative();
    wl_display_flush(m_connection.display());
  }
  return true;
}

bool PopupSurface::retarget(const PopupSurfaceConfig& config) {
  if (m_surface == nullptr || m_popup == nullptr) {
    return false;
  }
  if (xdg_popup_get_version(m_popup) < XDG_POPUP_REPOSITION_SINCE_VERSION) {
    return resize(config.width, config.height) && repositionAnchor(config);
  }
  m_config.width = std::max(config.width, 1U);
  m_config.height = std::max(config.height, 1U);
  m_config.anchorX = config.anchorX;
  m_config.anchorY = config.anchorY;
  m_config.anchorWidth = std::max(config.anchorWidth, 1);
  m_config.anchorHeight = std::max(config.anchorHeight, 1);
  m_config.anchor = config.anchor;
  m_config.gravity = config.gravity;
  m_config.constraintAdjustment = config.constraintAdjustment;
  m_config.offsetX = config.offsetX;
  m_config.offsetY = config.offsetY;
  m_pendingWidth = m_config.width;
  m_pendingHeight = m_config.height;
  xdg_positioner* positioner = createPositioner(m_connection.xdgWmBase(), m_config);
  if (positioner == nullptr) {
    return false;
  }
  xdg_popup_reposition(m_popup, positioner, ++m_repositionToken);
  xdg_positioner_destroy(positioner);
  wl_display_flush(m_connection.display());
  return true;
}

void PopupSurface::handleXdgSurfaceConfigure(void* data, xdg_surface* surface, std::uint32_t serial) {
  auto* self = static_cast<PopupSurface*>(data);
  xdg_surface_ack_configure(surface, serial);

  // The sequence is complete. If a newer reposition is still unanswered, this one placed the popup for an older
  // request: keep the newest request's size instead of rendering at a stale one.
  if (const auto geometry = std::exchange(self->m_sequenceGeometry, std::nullopt);
      geometry.has_value() && self->m_repositionedToken == self->m_repositionToken) {
    self->m_appliedToken = self->m_repositionToken;
    self->m_configuredX = geometry->x;
    self->m_configuredY = geometry->y;
    if (geometry->width > 0) {
      self->m_pendingWidth = static_cast<std::uint32_t>(geometry->width);
    }
    if (geometry->height > 0) {
      self->m_pendingHeight = static_cast<std::uint32_t>(geometry->height);
    }
  }

  const std::uint32_t width = self->m_pendingWidth == 0 ? self->m_config.width : self->m_pendingWidth;
  const std::uint32_t height = self->m_pendingHeight == 0 ? self->m_config.height : self->m_pendingHeight;
  self->Surface::onConfigure(std::max(1U, width), std::max(1U, height));
}

void PopupSurface::handlePopupConfigure(
    void* data, xdg_popup* /*popup*/, std::int32_t x, std::int32_t y, std::int32_t width, std::int32_t height
) {
  auto* self = static_cast<PopupSurface*>(data);
  kLog.debug("{} configured {} {} {}x{}", self->m_config.grab ? "popup" : "tooltip", x, y, width, height); // E2E: tests/e2e/files_submenu.sh
  self->m_sequenceGeometry = {.x = x, .y = y, .width = width, .height = height};
}

void PopupSurface::handlePopupDone(void* data, xdg_popup* popup) {
  auto* self = static_cast<PopupSurface*>(data);
  if (self->m_popup == nullptr || self->m_popup != popup) {
    return;
  }
  self->setRunning(false);
  auto callback = std::move(self->m_dismissedCallback);
  if (callback) {
    callback();
  }
}

void PopupSurface::handlePopupRepositioned(void* data, xdg_popup* /*popup*/, std::uint32_t token) {
  static_cast<PopupSurface*>(data)->m_repositionedToken = token;
}

bool PopupSurface::initializeAsChild(xdg_surface* parentXdgSurface, wl_output* output, PopupSurfaceConfig config) {
  if (parentXdgSurface == nullptr || !m_connection.hasXdgShell()) {
    kLog.warn("submenu popup skipped: missing parent xdg_surface or xdg-shell");
    return false;
  }

  std::int32_t bufferScale = 1;
  if (const auto* wlOutput = m_connection.findOutputByWl(output); wlOutput != nullptr) {
    bufferScale = wlOutput->scale;
    setConfiguredScaleNumerator(
        wlOutput->configuredScaleNumerator > 0 ? static_cast<std::uint32_t>(wlOutput->configuredScaleNumerator) : 1U
    );
  }
  setBufferScale(bufferScale);

  if (!createWlSurface()) {
    return false;
  }

  m_connection.registerSurfaceOutput(m_surface, output);

  m_config = config;
  m_config.anchorWidth = std::max(m_config.anchorWidth, 1);
  m_config.anchorHeight = std::max(m_config.anchorHeight, 1);
  m_config.width = std::max(m_config.width, 1U);
  m_config.height = std::max(m_config.height, 1U);

  m_pendingWidth = m_config.width;
  m_pendingHeight = m_config.height;

  m_xdgSurface = xdg_wm_base_get_xdg_surface(m_connection.xdgWmBase(), m_surface);
  if (m_xdgSurface == nullptr) {
    destroySurface();
    return false;
  }
  xdg_surface_add_listener(m_xdgSurface, &kXdgSurfaceListener, this);

  xdg_positioner* positioner = createPositioner(m_connection.xdgWmBase(), m_config);
  if (positioner == nullptr) {
    destroyRoleObjects();
    destroySurface();
    return false;
  }

  // popup-of-popup: pass the parent xdg_surface directly
  m_popup = xdg_surface_get_popup(m_xdgSurface, parentXdgSurface, positioner);
  xdg_positioner_destroy(positioner);
  if (m_popup == nullptr) {
    destroyRoleObjects();
    destroySurface();
    return false;
  }

  xdg_popup_add_listener(m_popup, &kPopupListener, this);

  wireGrab();

  // The roundtrip pumps the event queue, which can re-enter input dispatch and destroy
  // this popup mid-init (e.g. the owning menu closes on the same press that opened it).
  // Hold a liveness token so we never touch freed `this` once the roundtrip returns.
  auto alive = m_alive;
  const int roundtripResult = commitAndAwaitConfigure();
  if (!*alive) {
    return false;
  }
  if (roundtripResult < 0) {
    const wl_interface* iface = nullptr;
    std::uint32_t objectId = 0;
    const std::uint32_t code = wl_display_get_protocol_error(m_connection.display(), &iface, &objectId);
    kLog.warn("submenu popup: initial roundtrip failed: {}#{} code {}", iface != nullptr ? iface->name : "?", objectId, code);
    unenrollFromGrabHost();
    destroyRoleObjects();
    destroySurface();
    return false;
  }

  setRunning(true);
  return true;
}

void PopupSurface::destroyRoleObjects() {
  m_repositionedToken = m_repositionToken;
  m_appliedToken = m_repositionToken;
  m_sequenceGeometry.reset();
  if (m_popup != nullptr) {
    xdg_popup* popup = m_popup;
    m_popup = nullptr;
    xdg_popup_destroy(popup);
  }
  if (m_xdgSurface != nullptr) {
    xdg_surface* surface = m_xdgSurface;
    m_xdgSurface = nullptr;
    xdg_surface_destroy(surface);
  }
}
