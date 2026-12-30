#include "assist/hover_clicker.h"
#include "assist/magnifier.h"
#include "assist/text_input.h"
#include "core/log.h"
#include "core/session_state.h"
#include "input/cursor.h"
#include "input/cursor_internal.h"
#include "input/input_capture.h"
#include "output/screens.h"
#include "overview/overview.h"
#include "policy/seat_part.h"
#include "policy/server_requests.h"
#include "scene/scene_layers.h"
#include "seat/focus.h"
#include "seat/focus_grab.h"
#include "surface/client_protocols.h"
#include "surface/dsk_surface.h"
#include "view/view.h"
// clang-format off
#include <linux/input-event-codes.h>
// clang-format on


namespace andromeda {

  using namespace cursor_detail;

  namespace {
    constexpr Logger kLog("cursor");
  } // namespace

  void Cursor::onTouchDown(Cursor* self, void* data) {
    self->handleTouchDown(data);
  }

  void Cursor::onTouchUp(Cursor* self, void* data) {
    self->handleTouchUp(data);
  }

  void Cursor::onTouchMotion(Cursor* self, void* data) {
    self->handleTouchMotion(data);
  }

  void Cursor::onTouchCancel(Cursor* self, void* data) {
    self->handleTouchCancel(data);
  }

  void Cursor::onTouchFrame(Cursor* self, void* /*data*/) {
    self->handleTouchFrame();
  }

  void Cursor::handleTouchDown(void* data) {
    if (!m_context.requests.touchOn() || m_context.requests.desktopCovered()) {
      return;
    }
    flushMotion();
    if (InputCapture* capture = m_context.parts.inputCapture.get(); capture != nullptr) {
      capture->suspend();
    }
    auto* event = static_cast<wlr_touch_down_event*>(data);
    m_context.requests.notifyInputActivity();
    m_context.requests.otherInputUsed();
    m_context.requests.remapTouches();
    if (HoverClicker* hover = m_context.parts.hoverClicker.get(); hover != nullptr) {
      hover->touch(event->touch_id, true);
    }

    double lx = 0;
    double ly = 0;
    touchPoint(event->touch->base, event->x, event->y, &lx, &ly);
    touchDown(event->time_msec, event->touch_id, lx, ly);
  }

  void Cursor::touchPoint(wlr_input_device& device, double x, double y, double* lx, double* ly) const {
    wlr_cursor_absolute_to_layout_coords(m_cursor, &device, x, y, lx, ly);
    m_context.parts.magnifier->contentAt(*lx, *ly);
  }

  void Cursor::touchDown(uint32_t timeMsec, int32_t touchId, double lx, double ly) {
    double sx = 0;
    double sy = 0;
    wlr_surface* surface = nullptr;
    LayerSurface* layer = nullptr;
    View* view = m_context.focus.viewAt(lx, ly, &surface, &sx, &sy, &layer);

    // In the overview one touch point is the left button, so a tap clicks and travel drags a card; panels keep their
    // touch.
    if (Overview* overview = m_context.parts.overview.get(); overview != nullptr
        && overview->active()
        && !m_context.model.session.locked()
        && !overviewPassthroughLayer(layer)) {
      if (overview->interactive() && !m_overviewTouch) {
        m_overviewTouch = OverviewTouch{.touchId = touchId, .lastX = lx, .lastY = ly};
        overview->handleButton(BTN_LEFT, true, lx, ly, timeMsec, ov::HoldSource::touch(touchId));
      } else if (!overview->interactive() && !m_closeHeldTouch) {
        m_closeHeldTouch = CloseHeldTouch{.touchId = touchId, .lastX = lx, .lastY = ly};
      }
      return;
    }

    if (!m_context.model.session.locked() && m_context.focus.exclusiveKeyboardLayer() == nullptr) {
      // A tap on a tab bar selects that tab, as a left click does.
      if (const std::optional<TabHit> hit = tabBarHitAt(m_context, lx, ly, surface, view, layer)) {
        if (hit->part != TabBarPart::Tab) {
          Workspace* home = hit->tab->workspace();
          if (View* target = home != nullptr
                  ? home->tabs().cycleFrom(hit->tab, hit->part == TabBarPart::PreviousTab ? -1 : 1)
                  : nullptr) {
            m_context.focus.focusView(target, FocusReason::PointerPress);
          }
        } else {
          m_context.focus.focusView(hit->tab, FocusReason::PointerPress);
        }
        return;
      }
    }

    if (surface != nullptr
        && !m_trackerTouch
        && !m_context.model.session.locked()
        && m_context.model.protocols.dskSurfaces != nullptr) {
      if (const std::optional<bool> horizontal =
              m_context.model.protocols.dskSurfaces->dragAxisHorizontal(surface, sx, sy)) {
        m_trackerTouch = TrackerTouch{
            .touchId = touchId,
            .drag = {.surface = surface, .sx = sx, .sy = sy, .startX = lx, .startY = ly, .horizontal = *horizontal},
            .lastX = lx,
            .lastY = ly,
        };
      }
    }

    if (m_context.parts.focusGrabs != nullptr) {
      m_context.parts.focusGrabs->press(surface);
    }
    if (surface != nullptr) {
      if (InputMethodRelay* relay = m_context.parts.inputMethodRelay.get()) {
        relay->tapDown(TextFieldTap::Contact::Finger, surface, touchId, lx, ly);
      }
      // Focus the touched view (click-to-focus equivalent).
      if (!m_context.model.session.locked() && m_context.focus.exclusiveKeyboardLayer() == nullptr) {
        if (layer != nullptr) {
          if (!isXdgPopupSurface(surface)) {
            layer->focus();
          }
        } else if (view != nullptr && !isXdgPopupSurface(surface)) {
          m_context.focus.focusView(view, FocusReason::PointerPress);
        }
      }
      wlr_seat_touch_notify_down(m_context.above.seat->wlr(), surface, timeMsec, touchId, sx, sy);
    }
  }

  void Cursor::handleTouchUp(void* data) {
    auto* event = static_cast<wlr_touch_up_event*>(data);
    m_context.requests.notifyIdleActivity();
    if (HoverClicker* hover = m_context.parts.hoverClicker.get(); hover != nullptr) {
      hover->touch(event->touch_id, false);
    }
    touchUp(event->time_msec, event->touch_id);
  }

  void Cursor::touchUp(uint32_t timeMsec, int32_t touchId) {
    if (m_overviewTouch && m_overviewTouch->touchId == touchId) {
      const OverviewTouch touch = *m_overviewTouch;
      m_overviewTouch.reset();
      if (Overview* overview = m_context.parts.overview.get(); overview != nullptr && overview->active()) {
        overview->handleButton(BTN_LEFT, false, touch.lastX, touch.lastY, timeMsec, ov::HoldSource::touch(touchId));
      }
      return;
    }
    if (m_closeHeldTouch && m_closeHeldTouch->touchId == touchId) {
      m_closeHeldTouch->up = true;
      return;
    }
    if (m_trackerTouch && m_trackerTouch->touchId == touchId) {
      const bool claimed = m_trackerTouch->drag.claimed;
      m_trackerTouch.reset();
      if (claimed) {
        // The client already got a cancel for this point.
        m_context.model.protocols.dskSurfaces->endSwipe(timeMsec);
        if (InputMethodRelay* relay = m_context.parts.inputMethodRelay.get()) {
          relay->tapCancel();
        }
        return;
      }
    }
    wlr_seat_touch_notify_up(m_context.above.seat->wlr(), timeMsec, touchId);
    if (InputMethodRelay* relay = m_context.parts.inputMethodRelay.get()) {
      relay->tapUp(touchId);
    }
  }

  void Cursor::handleTouchMotion(void* data) {
    auto* event = static_cast<wlr_touch_motion_event*>(data);
    m_context.requests.notifyMotionActivity();

    wlr_seat* seat = m_context.above.seat->wlr();
    if (m_overviewTouch && m_overviewTouch->touchId == event->touch_id) {
      touchPoint(event->touch->base, event->x, event->y, &m_overviewTouch->lastX, &m_overviewTouch->lastY);
      if (Overview* overview = m_context.parts.overview.get(); overview != nullptr && overview->active()) {
        overview->handleMotion(
            m_overviewTouch->lastX, m_overviewTouch->lastY, event->time_msec, ov::HoldSource::touch(event->touch_id)
        );
      }
      return;
    }
    if (m_closeHeldTouch && m_closeHeldTouch->touchId == event->touch_id) {
      if (!m_closeHeldTouch->up) {
        touchPoint(event->touch->base, event->x, event->y, &m_closeHeldTouch->lastX, &m_closeHeldTouch->lastY);
      }
      return;
    }
    if (m_trackerTouch && m_trackerTouch->touchId == event->touch_id) {
      double tx = 0;
      double ty = 0;
      touchPoint(event->touch->base, event->x, event->y, &tx, &ty);
      if (handleTrackerTouchMotion(event->time_msec, tx, ty)) {
        return;
      }
    }
    wlr_touch_point* point = wlr_seat_touch_get_point(seat, event->touch_id);
    if (point == nullptr) {
      kLog.warn("touch motion id={} has no active seat point", event->touch_id);
      return;
    }
    if (point->surface == nullptr) {
      kLog.warn("touch motion id={} has no target surface", event->touch_id);
      return;
    }

    double lx = 0;
    double ly = 0;
    touchPoint(event->touch->base, event->x, event->y, &lx, &ly);

    if (InputMethodRelay* relay = m_context.parts.inputMethodRelay.get()) {
      relay->tapMotion(event->touch_id, lx, ly);
    }

    double sx = 0;
    double sy = 0;
    if (!surfaceLocalCoordinates(
            m_context.model.layers.scene(), point->surface, surfaceScale(point->surface), lx, ly, &sx, &sy
        )) {
      kLog.warn(
          "touch motion id={} could not map target surface {} at layout=({}, {})", event->touch_id,
          static_cast<void*>(point->surface), lx, ly
      );
      return;
    }
    wlr_seat_touch_notify_motion(seat, event->time_msec, event->touch_id, sx, sy);
  }

  void Cursor::handleTouchCancel(void* data) {
    auto* event = static_cast<wlr_touch_cancel_event*>(data);
    m_context.requests.notifyIdleActivity();
    if (HoverClicker* hover = m_context.parts.hoverClicker.get(); hover != nullptr) {
      hover->touch(event->touch_id, false);
    }
    if (m_overviewTouch && m_overviewTouch->touchId == event->touch_id) {
      m_overviewTouch.reset();
      if (Overview* overview = m_context.parts.overview.get(); overview != nullptr && overview->active()) {
        overview->cancelDrag(ov::HoldSource::touch(event->touch_id));
      }
    }
    if (m_closeHeldTouch && m_closeHeldTouch->touchId == event->touch_id) {
      m_closeHeldTouch.reset();
    }
    if (m_trackerTouch && m_trackerTouch->drag.claimed) {
      m_context.model.protocols.dskSurfaces->cancelSwipe();
    }
    m_trackerTouch.reset();
    if (InputMethodRelay* relay = m_context.parts.inputMethodRelay.get()) {
      relay->tapCancel();
    }

    wlr_seat* seat = m_context.above.seat->wlr();
    // Find the first client with an active touch point, then cancel outside
    // the iteration: wlr_seat_touch_notify_cancel may mutate the list.
    wlr_seat_client* client = nullptr;
    wlr_touch_point* point;
    wl_list_for_each(point, &seat->touch_state.touch_points, link) {
      if (point->client != nullptr) {
        client = point->client;
        break;
      }
    }
    if (client != nullptr) {
      wlr_seat_touch_notify_cancel(seat, client);
    }
  }

  void Cursor::handleTouchFrame() { wlr_seat_touch_notify_frame(m_context.above.seat->wlr()); }

  bool Cursor::handleTrackerTouchMotion(uint32_t timeMsec, double lx, double ly) {
    DskSurfaceManager* dsk = m_context.model.protocols.dskSurfaces.get();
    TrackerTouch& touch = *m_trackerTouch;
    if (touch.drag.claimed) {
      dsk->updateSwipe(lx - touch.lastX, ly - touch.lastY, timeMsec);
    } else {
      const double dx = lx - touch.drag.startX;
      const double dy = ly - touch.drag.startY;
      if (std::hypot(dx, dy) < kTrackerDragSlop) {
        return false;
      }
      const bool alongAxis = touch.drag.horizontal ? std::abs(dx) > std::abs(dy) : std::abs(dy) > std::abs(dx);
      if (m_context.model.session.locked()
          || !alongAxis
          || !dsk->beginSwipe(touch.drag.surface, touch.drag.sx, touch.drag.sy, 0, timeMsec)) {
        m_trackerTouch.reset();
        return false;
      }
      touch.drag.claimed = true;
      wlr_seat* seat = m_context.above.seat->wlr();
      if (wlr_touch_point* point = wlr_seat_touch_get_point(seat, touch.touchId); point != nullptr && point->client) {
        wlr_seat_touch_notify_cancel(seat, point->client);
      }
      dsk->updateSwipe(dx, dy, timeMsec);
    }
    touch.lastX = lx;
    touch.lastY = ly;
    for (const auto& output : m_context.model.screens.all()) {
      output->requestFrame();
    }
    return true;
  }

  bool Cursor::processTrackerDragMotion(uint32_t timeMsec, double oldX, double oldY) {
    if (!m_trackerDrag) {
      return false;
    }
    DskSurfaceManager* dsk = m_context.model.protocols.dskSurfaces.get();
    if (m_context.model.session.locked()) {
      if (m_trackerDrag->claimed) {
        dsk->cancelSwipe();
      }
      m_trackerDrag.reset();
      return false;
    }
    if (m_trackerDrag->claimed) {
      dsk->updateSwipe(m_cursor->x - oldX, m_cursor->y - oldY, timeMsec);
      for (const auto& output : m_context.model.screens.all()) {
        output->requestFrame();
      }
      return true;
    }
    const double dx = m_cursor->x - m_trackerDrag->startX;
    const double dy = m_cursor->y - m_trackerDrag->startY;
    if (std::hypot(dx, dy) < kTrackerDragSlop) {
      return false;
    }
    // A drag across the tracker's axis stays the client's (a slider, a text selection).
    const bool alongAxis = m_trackerDrag->horizontal ? std::abs(dx) > std::abs(dy) : std::abs(dy) > std::abs(dx);
    if (!alongAxis || !dsk->beginSwipe(m_trackerDrag->surface, m_trackerDrag->sx, m_trackerDrag->sy, 0, timeMsec)) {
      m_trackerDrag.reset();
      return false;
    }
    m_trackerDrag->claimed = true;
    // The leave ends the client's press: toolkits drop a pressed state when the pointer leaves.
    wlr_seat_pointer_notify_clear_focus(m_context.above.seat->wlr());
    dsk->updateSwipe(dx, dy, timeMsec);
    for (const auto& output : m_context.model.screens.all()) {
      output->requestFrame();
    }
    return true;
  }

} // namespace andromeda
