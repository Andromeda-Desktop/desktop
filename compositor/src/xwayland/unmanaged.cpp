#include "xwayland/unmanaged.h"

#include "core/animation_loop.h"
#include "core/session_state.h"
#include "output/output.h"
#include "output/screens.h"
#include "policy/cursor_part.h"
#include "policy/policy_context.h"
#include "policy/seat_part.h"
#include "policy/xwayland_part.h"
#include "scene/scene_layers.h"
#include "scene/surface_shape.h"
#include "server/focus.h"
#include "surface/client_protocols.h"
#include "surface/dsk_surface.h"
#include "view/view.h"
#include "view/windows.h"
#include "wlr.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace andromeda {

  namespace {

    // An override-redirect window that takes the keyboard says so through its window type. A managed menu or dropdown
    // is focused by the window manager, as on X11; a tooltip, notification or drag icon never is.
    bool takesKeyboard(const wlr_xwayland_surface* xsurface) {
      if (wlr_xwayland_surface_has_window_type(xsurface, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_NOTIFICATION)
          || wlr_xwayland_surface_icccm_input_model(xsurface) == WLR_ICCCM_INPUT_MODEL_NONE) {
        return false;
      }
      if (xsurface->override_redirect) {
        return wlr_xwayland_surface_override_redirect_wants_focus(xsurface);
      }
      return !wlr_xwayland_surface_has_window_type(xsurface, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_TOOLTIP)
          && !wlr_xwayland_surface_has_window_type(xsurface, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_DND);
    }

    bool isMenu(const wlr_xwayland_surface* xsurface) {
      constexpr std::array kMenus{
          WLR_XWAYLAND_NET_WM_WINDOW_TYPE_MENU, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_DROPDOWN_MENU,
          WLR_XWAYLAND_NET_WM_WINDOW_TYPE_POPUP_MENU, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_COMBO
      };
      return std::ranges::any_of(kMenus, [xsurface](auto type) {
        return wlr_xwayland_surface_has_window_type(xsurface, type);
      });
    }

    // A drag icon follows the pointer and has no way in or out of its own.
    bool isDragIcon(const wlr_xwayland_surface* xsurface) {
      return wlr_xwayland_surface_has_window_type(xsurface, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_DND);
    }

    // The window a popup belongs to: the one it names, else the focused or newest window of its process.
    const View* ownerOf(const PolicyContext& context, const wlr_xwayland_surface* xsurface) {
      for (const wlr_xwayland_surface* parent = xsurface->parent; parent != nullptr; parent = parent->parent) {
        if (parent->surface != nullptr) {
          if (const View* view = View::fromSurface(parent->surface); view != nullptr) {
            return view;
          }
        }
      }
      const View* found = nullptr;
      for (const auto& view : context.model.windows.registry().all()) {
        if (xsurface->pid > 0
            && view->mapped()
            && view->xwayland()
            && view->pid() == xsurface->pid
            && (found == nullptr || view->activated())) {
          found = view.get();
        }
      }
      return found;
    }

  } // namespace

  XwaylandUnmanaged::XwaylandUnmanaged(const PolicyContext& context, wlr_xwayland_surface* xsurface)
      : m_context(context), m_xsurface(xsurface) {
    m_tree = wlr_scene_tree_create(context.model.layers.xwaylandUnmanaged());
    m_surfaces = wlr_scene_subsurface_tree_create(m_tree, xsurface->surface);
    syncPosition();
    wlr_scene_node_set_enabled(&m_tree->node, xsurface->surface->mapped);

    m_map.notify = onMap;
    wl_signal_add(&xsurface->surface->events.map, &m_map);
    m_unmap.notify = onUnmap;
    wl_signal_add(&xsurface->surface->events.unmap, &m_unmap);
    m_setGeometry.notify = onSetGeometry;
    wl_signal_add(&xsurface->events.set_geometry, &m_setGeometry);
    m_requestConfigure.notify = onRequestConfigure;
    wl_signal_add(&xsurface->events.request_configure, &m_requestConfigure);
    m_commit.notify = onCommit;
    wl_signal_add(&xsurface->surface->events.commit, &m_commit);
    m_shapeChanged.notify = onShapeChanged;
    wl_signal_add(context.above.xwayland->shapeChanged(), &m_shapeChanged);
    m_context.model.animation.add(*this);
    if (xsurface->surface->mapped) {
      handleMap();
    }
  }

  XwaylandUnmanaged::~XwaylandUnmanaged() {
    m_context.model.animation.remove(*this);
    wl_list_remove(&m_map.link);
    wl_list_remove(&m_unmap.link);
    wl_list_remove(&m_setGeometry.link);
    wl_list_remove(&m_requestConfigure.link);
    wl_list_remove(&m_commit.link);
    wl_list_remove(&m_shapeChanged.link);
    releaseKeyboard();
    wlr_scene_node_destroy(&m_tree->node);
  }

  void XwaylandUnmanaged::onMap(wl_listener* listener, void* /*data*/) {
    XwaylandUnmanaged* self = wl_container_of(listener, self, m_map); // NOLINT(modernize-use-auto)
    self->handleMap();
  }

  void XwaylandUnmanaged::onUnmap(wl_listener* listener, void* /*data*/) {
    XwaylandUnmanaged* self = wl_container_of(listener, self, m_unmap); // NOLINT(modernize-use-auto)
    self->handleUnmap();
  }

  void XwaylandUnmanaged::onSetGeometry(wl_listener* listener, void* /*data*/) {
    XwaylandUnmanaged* self = wl_container_of(listener, self, m_setGeometry); // NOLINT(modernize-use-auto)
    self->handleSetGeometry();
  }

  void XwaylandUnmanaged::onRequestConfigure(wl_listener* listener, void* data) {
    XwaylandUnmanaged* self = wl_container_of(listener, self, m_requestConfigure); // NOLINT(modernize-use-auto)
    self->handleRequestConfigure(static_cast<const wlr_xwayland_surface_configure_event*>(data));
  }

  void XwaylandUnmanaged::onCommit(wl_listener* listener, void* /*data*/) {
    XwaylandUnmanaged* self = wl_container_of(listener, self, m_commit); // NOLINT(modernize-use-auto)
    self->updateShape();
  }

  void XwaylandUnmanaged::onShapeChanged(wl_listener* listener, void* data) {
    XwaylandUnmanaged* self = wl_container_of(listener, self, m_shapeChanged); // NOLINT(modernize-use-auto)
    if (data == self->m_xsurface->surface) {
      self->updateShape();
    }
  }

  void XwaylandUnmanaged::updateShape() {
    wlr_surface* surface = m_xsurface->surface;
    applySurfaceTreeShape(&m_tree->node, surface, m_context.above.xwayland->surfaceShape(surface));
  }

  void XwaylandUnmanaged::handleMap() {
    syncPosition();
    wlr_scene_node_set_enabled(&m_tree->node, true);
    wlr_scene_node_raise_to_top(&m_tree->node);
    if (!isDragIcon(m_xsurface)) {
      const wlr_cursor* pointer = m_context.above.cursor->wlr();
      m_anchorX = pointer->x;
      m_anchorY = pointer->y;
      m_motion.open(m_context.model.popupReturns, place(), !isMenu(m_xsurface));
      updateShape();
      if (Output* shown = output()) {
        shown->requestFrame();
      }
    }
    if (!takesKeyboard(m_xsurface)
        || m_context.model.session.locked()
        || m_context.focus.exclusiveKeyboardLayer() != nullptr) {
      return;
    }
    // A menu that takes the keyboard: the window it belongs to keeps its activated chrome, as with an xdg popup.
    wlr_seat* seat = m_context.above.seat->wlr();
    if (seat->drag == nullptr && wlr_seat_keyboard_has_grab(seat)) {
      wlr_seat_keyboard_end_grab(seat);
    }
    m_context.focus.enterKeyboard(m_xsurface->surface, KeyboardGrab::Respect);
    // An override-redirect window sets X input focus itself; a managed one waits for the window manager. The
    // activated window reclaims it when it takes the seat back.
    if (!m_xsurface->override_redirect) {
      m_context.above.xwayland->activateSurface(m_xsurface, true);
    }
  }

  PopupPlace XwaylandUnmanaged::place() const {
    return {
        .host = m_context.model.layers.xwaylandUnmanaged(),
        .surfaces = m_surfaces,
        .width = static_cast<int>(std::lround(m_xsurface->width / m_scale)),
        .height = static_cast<int>(std::lround(m_xsurface->height / m_scale)),
        .scale = m_scale,
        .anchorX = m_anchorX - m_tree->node.x,
        .anchorY = m_anchorY - m_tree->node.y,
    };
  }

  Output* XwaylandUnmanaged::output() const {
    const PopupPlace at = place();
    return m_context.model.screens.at(m_tree->node.x + at.width / 2.0, m_tree->node.y + at.height / 2.0);
  }

  bool XwaylandUnmanaged::tickAnimations(double nowMsec) {
    if (m_motion.tick(nowMsec)) {
      m_motion.apply(place());
      updateShape();
    }
    return hasActiveAnimations();
  }

  bool XwaylandUnmanaged::animatesOn(const Output* output) const {
    const PopupPlace at = place();
    const wlr_box own{m_tree->node.x, m_tree->node.y, at.width, at.height};
    const wlr_box screen = output->layoutBox();
    wlr_box common{};
    return wlr_box_intersection(&common, &own, &screen);
  }

  void XwaylandUnmanaged::handleUnmap() {
    if (!isDragIcon(m_xsurface)) {
      m_motion.close(
          m_context.model.popupReturns, m_context.model.animation, m_context.model.protocols.dskSurfaces.get(),
          output(), place(), nullptr
      );
    }
    wlr_scene_node_set_enabled(&m_tree->node, false);
    releaseKeyboard();
  }

  void XwaylandUnmanaged::releaseKeyboard() {
    wlr_seat* seat = m_context.above.seat->wlr();
    if (m_xsurface->surface == nullptr || seat->keyboard_state.focused_surface != m_xsurface->surface) {
      return;
    }
    m_context.focus.restoreActivatedViewKeyboardFocus();
    if (seat->keyboard_state.focused_surface == m_xsurface->surface) {
      m_context.focus.clearKeyboardFocus();
    }
  }

  void XwaylandUnmanaged::handleSetGeometry() { syncPosition(); }

  void XwaylandUnmanaged::syncPosition() {
    XwaylandRegion region = m_context.above.xwayland->regionAtX(m_xsurface->x, m_xsurface->y);
    int x = region.toLayoutX(m_xsurface->x);
    int y = region.toLayoutY(m_xsurface->y);
    if (m_context.above.xwayland->gamesOnly()) {
      const View* owner = ownerOf(m_context, m_xsurface);
      if (owner == nullptr) {
        // A splash screen centred on the X screen, which is larger than the layout: its middle keeps its place.
        x = region.toLayoutX(m_xsurface->x + (m_xsurface->width / 2)) - (m_xsurface->width / 2);
        y = region.toLayoutY(m_xsurface->y + (m_xsurface->height / 2)) - (m_xsurface->height / 2);
        region = region.atLayoutSize();
      } else if (owner->xwaylandScale() != region.scale) {
        // A menu of an ordinary window keeps clear of the end of the X screen, which lies beyond the end of the output.
        region = region.atLayoutSize();
        const int right = region.layout.x + region.layout.width - m_xsurface->width;
        const int bottom = region.layout.y + region.layout.height - m_xsurface->height;
        x = std::max(region.layout.x, std::min(region.toLayoutX(m_xsurface->x), right));
        y = std::max(region.layout.y, std::min(region.toLayoutY(m_xsurface->y), bottom));
      }
    }
    wlr_scene_node_set_position(&m_tree->node, x, y);
    if (region.scale != m_scale) {
      m_scale = region.scale;
      m_motion.apply(place());
    }
    updateShape();
  }

  void XwaylandUnmanaged::handleRequestConfigure(const wlr_xwayland_surface_configure_event* event) {
    m_context.above.xwayland->grantConfigureRequest(m_xsurface, event);
    // The configure setter already updates X geometry, so ConfigureNotify may report no further change.
    syncPosition();
  }

} // namespace andromeda
