#include "assist/assist_pointer.h"

#include "core/event_time.h"
#include "policy/policy_context.h"
#include "policy/server_requests.h"
#include "wlr.h"

extern "C" {
#include <wlr/interfaces/wlr_pointer.h>
}

namespace andromeda {

  namespace {
    constexpr wlr_pointer_impl kPointerImpl{.name = "andromeda-accessibility"};
  } // namespace

  void AssistPointer::Deleter::operator()(wlr_pointer* pointer) const {
    wlr_pointer_finish(pointer);
    delete pointer;
  }

  AssistPointer::AssistPointer(const PolicyContext& context) : m_context(context) {}

  AssistPointer::~AssistPointer() = default;

  void AssistPointer::move(double dx, double dy) {
    wlr_pointer& pointer = device();
    wlr_pointer_motion_event motion{
        .pointer = &pointer,
        .time_msec = monotonicMsec(),
        .delta_x = dx,
        .delta_y = dy,
        .unaccel_dx = dx,
        .unaccel_dy = dy,
    };
    wl_signal_emit_mutable(&pointer.events.motion, &motion);
    wl_signal_emit_mutable(&pointer.events.frame, nullptr);
  }

  void AssistPointer::button(uint32_t button, bool pressed) {
    wlr_pointer& pointer = device();
    wlr_pointer_button_event event{
        .pointer = &pointer,
        .time_msec = monotonicMsec(),
        .button = button,
        .state = pressed ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED,
    };
    wlr_pointer_notify_button(&pointer, &event);
    wl_signal_emit_mutable(&pointer.events.frame, nullptr);
  }

  void AssistPointer::wheel(bool vertical, int notches) {
    constexpr double kNotchDistance = 15.0;
    wlr_pointer& pointer = device();
    wlr_pointer_axis_event event{
        .pointer = &pointer,
        .time_msec = monotonicMsec(),
        .source = WL_POINTER_AXIS_SOURCE_WHEEL,
        .orientation = vertical ? WL_POINTER_AXIS_VERTICAL_SCROLL : WL_POINTER_AXIS_HORIZONTAL_SCROLL,
        .relative_direction = WL_POINTER_AXIS_RELATIVE_DIRECTION_IDENTICAL,
        .delta = kNotchDistance * notches,
        .delta_discrete = WLR_POINTER_AXIS_DISCRETE_STEP * notches,
    };
    wl_signal_emit_mutable(&pointer.events.axis, &event);
    wl_signal_emit_mutable(&pointer.events.frame, nullptr);
  }

  void AssistPointer::remove() {
    if (m_pointer != nullptr) {
      m_pointer.reset();
      m_context.requests.updateSeatCapabilities();
    }
  }

  wlr_pointer& AssistPointer::device() {
    if (m_pointer == nullptr) {
      auto* pointer = new wlr_pointer{};
      wlr_pointer_init(pointer, &kPointerImpl, "Andromeda accessibility pointer");
      m_pointer.reset(pointer);
      m_context.requests.addPointer(&pointer->base);
      m_context.requests.updateSeatCapabilities();
    }
    return *m_pointer;
  }

} // namespace andromeda
