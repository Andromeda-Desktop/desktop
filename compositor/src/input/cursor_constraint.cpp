#include "config/store.h"
#include "core/session_state.h"
#include "input/cursor.h"
#include "input/hover_clicker.h"
#include "layer/layer_surface.h"
#include "output/output.h"
#include "overview/overview.h"
#include "policy/policy_context.h"
#include "policy/seat_part.h"
#include "server/focus.h"
#include "view/view.h"
#include "wlr.h"
#include "xwayland/xwayland.h"

namespace andromeda {

  void Cursor::handleNewConstraint(wlr_pointer_constraint_v1* constraint) {
    wlr_surface* focused = m_context.above.seat->wlr()->pointer_state.focused_surface;
    if (focused != nullptr && focused == constraint->surface) {
      updateConstraintForSurface(focused);
      return;
    }
    // Games take the mouse again once they have the focus back, so the request can come after the focus.
    if (View* view = View::fromSurface(wlr_surface_get_root_surface(constraint->surface)); view != nullptr) {
      bringPointerToGame(*view);
    }
  }

  void Cursor::bringPointerToGame(View& view) {
    wlr_seat* seat = m_context.above.seat->wlr();
    if (!view.mapped()
        || !view.layoutFullscreen()
        || !view.scheduledActivated()
        || !view.onActiveWorkspace()
        || m_context.model.session.locked()
        || !isPassthrough()
        || m_context.parts.overview->active()
        || seat->drag != nullptr
        || seat->pointer_state.button_count != 0) {
      return;
    }
    const Output* output = view.currentOutput();
    if (output == nullptr) {
      return;
    }
    const wlr_box box = output->layoutBox();
    if (wlr_box_contains_point(&box, m_cursor->x, m_cursor->y)) {
      return;
    }
    wlr_pointer_constraint_v1* constraint = nullptr;
    wl_list_for_each(constraint, &m_protocols.constraints->constraints, link) {
      if (constraint->seat == seat && View::fromSurface(wlr_surface_get_root_surface(constraint->surface)) == &view) {
        (void)warpToView(view);
        return;
      }
    }
  }

  void Cursor::clearConstraint() { setActiveConstraint(nullptr); }

  void Cursor::onConstraintDestroy(Cursor* self, void* /*data*/) {
    self->handleConstraintDestroy();
  }

  void Cursor::handleConstraintDestroy() {
    // The client can end a lock by destroying the constraint. Apply its last
    // committed position hint before wlroots releases the constraint state.
    warpToConstraintHint(m_activeConstraint);
    m_constraintDestroy.disconnect();
    m_activeConstraint = nullptr;
    hoverPointerLock();
    // Cursor visibility belongs to the focused client and remains valid across
    // pointer-constraint transitions. Focus loss restores the theme cursor.
  }

  void Cursor::setActiveConstraint(wlr_pointer_constraint_v1* constraint) {
    if (m_activeConstraint == constraint) {
      return;
    }

    if (m_activeConstraint != nullptr) {
      wlr_pointer_constraint_v1* previous = m_activeConstraint;
      m_activeConstraint = nullptr;
      m_constraintDestroy.disconnect();
      warpToConstraintHint(previous);
      wlr_pointer_constraint_v1_send_deactivated(previous);
    }

    m_activeConstraint = constraint;
    hoverPointerLock();
    if (constraint == nullptr) {
      return;
    }

    m_constraintDestroy.connect(&constraint->events.destroy, this, onConstraintDestroy);
    wlr_pointer_constraint_v1_send_activated(constraint);
  }

  bool Cursor::pointerLocked() const {
    return m_activeConstraint != nullptr && m_activeConstraint->type == WLR_POINTER_CONSTRAINT_V1_LOCKED;
  }

  void Cursor::hoverPointerLock() {
    if (HoverClicker* hover = m_context.parts.hoverClicker.get(); hover != nullptr) {
      hover->hold(HoverHold::PointerLock, pointerLocked());
    }
  }

  bool Cursor::constraintSurfaceActive() const {
    if (m_activeConstraint == nullptr || m_activeConstraint->surface == nullptr) {
      return false;
    }
    wlr_surface* root = wlr_surface_get_root_surface(m_activeConstraint->surface);
    if (const LayerSurface* layer = LayerSurface::fromSurface(root)) {
      return layer->mapped();
    }
    View* view = View::fromSurface(root);
    return view != nullptr
        && view->mapped()
        && view->onActiveWorkspace()
        && (!ruleConstraintApplies(*view) || ruleConstraintEligible(*view));
  }

  void Cursor::updateConstraintForSurface(wlr_surface* surface) {
    if (m_context.model.session.locked() || !isPassthrough()) {
      setActiveConstraint(nullptr);
      return;
    }

    wlr_pointer_constraint_v1* constraint = nullptr;
    if (surface != nullptr) {
      constraint = wlr_pointer_constraints_v1_constraint_for_surface(
          m_protocols.constraints, surface, m_context.above.seat->wlr()
      );
      if (View* view = View::fromSurface(wlr_surface_get_root_surface(surface));
          view != nullptr && ruleConstraintApplies(*view) && !ruleConstraintEligible(*view)) {
        constraint = nullptr;
      }
    }
    setActiveConstraint(constraint);
  }

  void Cursor::releaseRuleConfinement(View& view) {
    m_hoverFocusInvalidated = false;
    const char* id = view.extForeignIdentifier();
    m_ruleConfinementView = id != nullptr ? id : "";
    m_ruleConfinementGeneration = configStore().generation();
    if (m_activeConstraint != nullptr
        && View::fromSurface(wlr_surface_get_root_surface(m_activeConstraint->surface)) == &view) {
      clearConstraint();
    }
  }

  bool Cursor::ruleConstraintApplies(View& view) const {
    const char* id = view.extForeignIdentifier();
    return view.confinePointer()
        || (id != nullptr && m_ruleConfinementView == id && m_ruleConfinementGeneration == configStore().generation());
  }

  bool Cursor::ruleConstraintEligible(View& view) const {
    return view.mapped()
        && view.onActiveWorkspace()
        && !m_context.model.session.locked()
        && isPassthrough()
        && !m_context.parts.overview->active()
        && m_context.above.seat->wlr()->drag == nullptr
        && View::fromSurface(m_context.above.seat->wlr()->keyboard_state.focused_surface) == &view;
  }

  void Cursor::confineRuleDelta(double* dx, double* dy) {
    View* view = View::fromSurface(m_context.above.seat->wlr()->keyboard_state.focused_surface);
    if (view == nullptr || !view->confinePointer() || !ruleConstraintEligible(*view)) {
      return;
    }
    Output* output = view->currentOutput();
    if (output == nullptr) {
      return;
    }
    // Scene coordinates include workspace movement; presented size excludes decorations and shadows.
    // Match the output's scene-root clipping at shared monitor edges.
    wlr_box bounds = view->presentedBox();
    if (!wlr_scene_node_coords(&view->sceneTree()->node, &bounds.x, &bounds.y)) {
      return;
    }
    const wlr_box outputBox = output->layoutBox();
    if (!wlr_box_intersection(&bounds, &bounds, &outputBox)
        || !wlr_box_contains_point(&bounds, m_cursor->x, m_cursor->y)) {
      return;
    }
    // An obscured window must not capture input belonging to a layer surface or another window.
    wlr_surface* surface = nullptr;
    double sx = 0;
    double sy = 0;
    if (m_context.focus.viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy, nullptr) != view) {
      return;
    }
    pixman_region32_t region{};
    pixman_region32_init_rect(&region, bounds.x, bounds.y, bounds.width, bounds.height);
    double x = 0;
    double y = 0;
    if (wlr_region_confine(&region, m_cursor->x, m_cursor->y, m_cursor->x + *dx, m_cursor->y + *dy, &x, &y)) {
      *dx = x - m_cursor->x;
      *dy = y - m_cursor->y;
    }
    pixman_region32_fini(&region);
  }

  void Cursor::warpToConstraintHint(wlr_pointer_constraint_v1* constraint) {
    if (constraint == nullptr || constraint->type != WLR_POINTER_CONSTRAINT_V1_LOCKED) {
      return;
    }
    if (!constraint->current.cursor_hint.enabled) {
      return;
    }

    wlr_seat* seat = m_context.above.seat->wlr();
    if (seat->pointer_state.focused_surface != constraint->surface) {
      return;
    }

    // The hint and the seat position are surface-local; the cursor moves in layout units.
    const double scale = surfaceScale(constraint->surface);
    double sx = seat->pointer_state.sx;
    double sy = seat->pointer_state.sy;
    double lx = m_cursor->x + ((constraint->current.cursor_hint.x - sx) / scale);
    double ly = m_cursor->y + ((constraint->current.cursor_hint.y - sy) / scale);
    wlr_cursor_warp(m_cursor, nullptr, lx, ly);
    hoverWarped();
    forwardEffectPointer();
    // Keep wlroots' surface-local pointer state in sync with the layout
    // cursor, avoiding a synthetic jump on the next pointer rebase.
    wlr_seat_pointer_warp(seat, constraint->current.cursor_hint.x, constraint->current.cursor_hint.y);
  }

  bool Cursor::confineDelta(double* dx, double* dy) const {
    if (m_activeConstraint == nullptr) {
      return true;
    }

    wlr_seat* seat = m_context.above.seat->wlr();
    if (seat->pointer_state.focused_surface != m_activeConstraint->surface) {
      return true;
    }

    // The region is surface-local; the deltas are in layout units.
    const double scale = surfaceScale(m_activeConstraint->surface);
    double sx = seat->pointer_state.sx;
    double sy = seat->pointer_state.sy;

    pixman_region32_t* region = &m_activeConstraint->region;
    pixman_box32_t* extents = pixman_region32_extents(region);
    pixman_region32_t fullSurface{};
    if (extents->x2 - extents->x1 == 0 || extents->y2 - extents->y1 == 0) {
      // Empty region means the whole surface.
      wlr_surface* surface = m_activeConstraint->surface;
      pixman_region32_init_rect(&fullSurface, 0, 0, surface->current.width, surface->current.height);
      region = &fullSurface;
    }

    double confinedX = 0;
    double confinedY = 0;
    const bool ok = wlr_region_confine(region, sx, sy, sx + (*dx * scale), sy + (*dy * scale), &confinedX, &confinedY);
    if (region == &fullSurface) {
      pixman_region32_fini(&fullSurface);
    }
    if (!ok) {
      return false;
    }

    *dx = (confinedX - sx) / scale;
    *dy = (confinedY - sy) / scale;
    return true;
  }

  double Cursor::surfaceScale(wlr_surface* surface) const {
    const Xwayland* xwayland = m_context.parts.xwayland.get();
    return xwayland != nullptr ? xwayland->surfaceScale(surface) : 1.0;
  }

} // namespace andromeda
