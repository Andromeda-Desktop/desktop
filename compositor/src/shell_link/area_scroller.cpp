#include "shell_link/area_scroller.h"

#include "core/event_time.h"
#include "core/session_state.h"
#include "desktop-unstable-v1-protocol.h"
#include "output/screens.h"
#include "policy/cursor_part.h"
#include "policy/overview_part.h"
#include "policy/policy_context.h"
#include "policy/seat_part.h"
#include "seat/focus.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <functional>
#include <ranges>
#include <wayland-server-protocol.h>

namespace andromeda {

  namespace {

    // Keeps a step inside what wl_pointer.axis_value120 carries.
    constexpr int32_t kMaxNotches = 100;
    // One click of a wheel, in the units of wl_pointer.axis and axis_value120.
    constexpr double kNotchDistance = 15.0;
    constexpr int32_t kNotchValue120 = 120;

    void forEachPointer(wlr_seat* seat, const wlr_surface* surface, const std::function<void(wl_resource*)>& send) {
      wlr_seat_client* client = wlr_seat_client_for_wl_client(seat, wl_resource_get_client(surface->resource));
      if (client == nullptr) {
        return;
      }
      wl_resource* pointer = nullptr;
      wl_resource_for_each(pointer, &client->pointers) {
        if (wlr_seat_client_from_pointer_resource(pointer) != nullptr) {
          send(pointer);
        }
      }
    }

    void sendFrame(wl_resource* pointer) {
      if (wl_resource_get_version(pointer) >= WL_POINTER_FRAME_SINCE_VERSION) {
        wl_pointer_send_frame(pointer);
      }
    }

  } // namespace

  AreaScroller::AreaScroller(const PolicyContext& context) : m_context(context) {}

  AreaScroller::~AreaScroller() {
    for (wl_resource* resource : m_resources) {
      wl_resource_set_user_data(resource, nullptr);
    }
  }

  void AreaScroller::create(wl_client* client, uint32_t id, wl_resource* output, int32_t x, int32_t y, bool allowed) {
    static const struct dsk_area_scroller_v1_interface kImplementation = {
        .destroy = &AreaScroller::handleDestroy,
        .step = &AreaScroller::handleStep,
    };
    wl_resource* resource = wl_resource_create(client, &dsk_area_scroller_v1_interface, 1, id);
    if (resource == nullptr) {
      wl_client_post_no_memory(client);
      return;
    }
    wl_resource_set_implementation(resource, &kImplementation, allowed ? this : nullptr, handleResourceDestroyed);
    if (!allowed) {
      return;
    }
    end();
    m_resources.push_back(resource);
    m_active = resource;

    wlr_output* screen = wlr_output_from_resource(output);
    wlr_box box{};
    if (screen != nullptr) {
      wlr_output_layout_get_box(m_context.model.screens.layout(), screen, &box);
    }
    if (x < 0 || y < 0 || x >= box.width || y >= box.height || blocked()) {
      end();
      return;
    }
    m_point = {static_cast<double>(box.x + x), static_cast<double>(box.y + y)};
    wlr_surface* surface = nullptr;
    double sx = 0;
    double sy = 0;
    LayerSurface* layer = nullptr;
    View* view = m_context.focus.viewAt(m_point.x, m_point.y, &surface, &sx, &sy, &layer);
    if (view == nullptr || surface == nullptr || layer != nullptr) {
      end();
      return;
    }
    m_view = view;
  }

  void AreaScroller::handleDestroy(wl_client* /*client*/, wl_resource* resource) { wl_resource_destroy(resource); }

  void AreaScroller::handleStep(wl_client* /*client*/, wl_resource* resource, int32_t notches) {
    auto* self = static_cast<AreaScroller*>(wl_resource_get_user_data(resource));
    if (self != nullptr && self->m_active == resource) {
      self->step(notches);
    }
  }

  void AreaScroller::handleResourceDestroyed(wl_resource* resource) {
    auto* self = static_cast<AreaScroller*>(wl_resource_get_user_data(resource));
    if (self == nullptr) {
      return;
    }
    std::erase(self->m_resources, resource);
    if (self->m_active == resource) {
      self->stop();
    }
  }

  void AreaScroller::step(int32_t notches) {
    const int32_t count = std::clamp(notches, -kMaxNotches, kMaxNotches);
    if (count == 0) {
      return;
    }
    wlr_surface* surface = nullptr;
    double sx = 0;
    double sy = 0;
    LayerSurface* layer = nullptr;
    const View* view = blocked() ? nullptr : m_context.focus.viewAt(m_point.x, m_point.y, &surface, &sx, &sy, &layer);
    if (view == nullptr || m_view != view || surface == nullptr || layer != nullptr || !reach(surface, sx, sy)) {
      end();
      return;
    }
    send(surface, count);
  }

  bool AreaScroller::blocked() const {
    wlr_seat* seat = m_context.above.seat->wlr();
    const CursorPart* cursor = m_context.above.cursor.get();
    return m_context.model.session.locked()
        || m_context.parts.sessionLock != nullptr
        || seat->drag != nullptr
        || wlr_seat_pointer_has_grab(seat)
        || !cursor->isPassthrough()
        || cursor->pointerConstrained()
        || (m_context.above.overview != nullptr && m_context.above.overview->active());
  }

  bool AreaScroller::reach(wlr_surface* surface, double sx, double sy) {
    wlr_seat* seat = m_context.above.seat->wlr();
    const wlr_surface* focused = seat->pointer_state.focused_surface;
    if (focused == surface) {
      leave();
      return true;
    }
    if (focused != nullptr && wl_resource_get_client(focused->resource) == wl_resource_get_client(surface->resource)) {
      if (seat->pointer_state.button_count != 0) {
        return false;
      }
      wlr_seat_pointer_notify_clear_focus(seat);
      wlr_seat_pointer_notify_frame(seat);
      m_taken = true;
    }
    if (m_entered != surface) {
      leave();
      enter(surface, sx, sy);
    } else if (sx != m_local.x || sy != m_local.y) {
      const uint32_t time = monotonicMsec();
      forEachPointer(seat, surface, [&](wl_resource* pointer) {
        if (std::ranges::contains(m_pointers, pointer)) {
          wl_pointer_send_motion(pointer, time, wl_fixed_from_double(sx), wl_fixed_from_double(sy));
          sendFrame(pointer);
        }
      });
      m_local = {sx, sy};
    }
    return true;
  }

  void AreaScroller::send(wlr_surface* surface, int32_t notches) const {
    const uint32_t time = monotonicMsec();
    forEachPointer(m_context.above.seat->wlr(), surface, [&](wl_resource* pointer) {
      // Without an enter of its own the client got one from the seat, on every wl_pointer it has.
      if (m_entered != nullptr && !std::ranges::contains(m_pointers, pointer)) {
        return;
      }
      const int version = wl_resource_get_version(pointer);
      if (version >= WL_POINTER_AXIS_SOURCE_SINCE_VERSION) {
        wl_pointer_send_axis_source(pointer, WL_POINTER_AXIS_SOURCE_WHEEL);
      }
      if (version >= WL_POINTER_AXIS_RELATIVE_DIRECTION_SINCE_VERSION) {
        wl_pointer_send_axis_relative_direction(
            pointer, WL_POINTER_AXIS_VERTICAL_SCROLL, WL_POINTER_AXIS_RELATIVE_DIRECTION_IDENTICAL
        );
      }
      if (version >= WL_POINTER_AXIS_VALUE120_SINCE_VERSION) {
        wl_pointer_send_axis_value120(pointer, WL_POINTER_AXIS_VERTICAL_SCROLL, notches * kNotchValue120);
      } else if (version >= WL_POINTER_AXIS_DISCRETE_SINCE_VERSION) {
        wl_pointer_send_axis_discrete(pointer, WL_POINTER_AXIS_VERTICAL_SCROLL, notches);
      }
      wl_pointer_send_axis(
          pointer, time, WL_POINTER_AXIS_VERTICAL_SCROLL, wl_fixed_from_double(kNotchDistance * notches)
      );
      sendFrame(pointer);
    });
  }

  void AreaScroller::enter(wlr_surface* surface, double sx, double sy) {
    wlr_seat* seat = m_context.above.seat->wlr();
    wlr_seat_client* client = wlr_seat_client_for_wl_client(seat, wl_resource_get_client(surface->resource));
    if (client == nullptr) {
      return;
    }
    const uint32_t serial = wlr_seat_client_next_serial(client);
    forEachPointer(seat, surface, [&](wl_resource* pointer) {
      wl_pointer_send_enter(pointer, serial, surface->resource, wl_fixed_from_double(sx), wl_fixed_from_double(sy));
      sendFrame(pointer);
      m_pointers.push_back(pointer);
    });
    m_entered = surface;
    m_local = {sx, sy};
    m_enteredDestroyed.connect(&surface->events.destroy, [this](void*) {
      m_entered = nullptr;
      m_pointers.clear();
      m_enteredDestroyed.disconnect();
    });
  }

  void AreaScroller::leave() {
    if (m_entered == nullptr) {
      return;
    }
    wlr_seat* seat = m_context.above.seat->wlr();
    wlr_seat_client* client = wlr_seat_client_for_wl_client(seat, wl_resource_get_client(m_entered->resource));
    if (client != nullptr) {
      const uint32_t serial = wlr_seat_client_next_serial(client);
      forEachPointer(seat, m_entered, [&](wl_resource* pointer) {
        if (std::ranges::contains(m_pointers, pointer)) {
          wl_pointer_send_leave(pointer, serial, m_entered->resource);
          sendFrame(pointer);
        }
      });
    }
    m_entered = nullptr;
    m_pointers.clear();
    m_enteredDestroyed.disconnect();
  }

  void AreaScroller::beforePointerEnter(wlr_surface* surface) {
    m_taken = false;
    if (m_entered != nullptr
        && wl_resource_get_client(surface->resource) == wl_resource_get_client(m_entered->resource)) {
      leave();
    }
  }

  void AreaScroller::viewHidden(const View* view) {
    // An unmapping window has already dropped its Refs, so an empty one counts as that window.
    if (m_active != nullptr && (!m_view || m_view == view)) {
      end();
    }
  }

  void AreaScroller::end() {
    if (m_active == nullptr) {
      return;
    }
    dsk_area_scroller_v1_send_gone(m_active);
    stop();
  }

  void AreaScroller::stop() {
    leave();
    m_active = nullptr;
    m_view.reset();
    if (m_taken) {
      m_taken = false;
      m_context.above.cursor->refreshPointerFocus();
    }
  }

} // namespace andromeda
