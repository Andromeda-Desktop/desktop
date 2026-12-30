#include "platform/input_events.h"
#include "tests/test_check.h"
#include "tests/test_main.h"
#include "wayland/wayland_seat.h"

#include <algorithm>
#include <vector>
#include <wayland-util.h>

// Several fingers at once (TouchEvent): the receiver keeps the fingers it takes, all at the same time, and any other
// finger is still a pointer.
namespace {

  struct Rig {
    WaylandSeat seat;
    std::vector<TouchEvent> touches;
    std::vector<PointerEvent> pointers;
    // Fingers left of this x belong to the receiver.
    double edge = 100.0;

    Rig() {
      seat.setPointerEventCallback([this](const PointerEvent& event) { pointers.push_back(event); });
      seat.setTouchEventCallback([this](const TouchEvent& event) {
        touches.push_back(event);
        return event.phase != TouchEvent::Phase::Down || event.sx < edge;
      });
    }
    void down(int id, double x) {
      WaylandSeat::handleTouchDown(
          &seat, nullptr, 1, 0, nullptr, id, wl_fixed_from_double(x), wl_fixed_from_double(5.0)
      );
      WaylandSeat::handleTouchFrame(&seat, nullptr);
    }
    void move(int id, double x) {
      WaylandSeat::handleTouchMotion(&seat, nullptr, 0, id, wl_fixed_from_double(x), wl_fixed_from_double(6.0));
      WaylandSeat::handleTouchFrame(&seat, nullptr);
    }
    void up(int id) {
      WaylandSeat::handleTouchUp(&seat, nullptr, 2, 0, id);
      WaylandSeat::handleTouchFrame(&seat, nullptr);
    }
    [[nodiscard]] long presses() const {
      return std::ranges::count_if(pointers, [](const PointerEvent& event) {
        return event.type == PointerEvent::Type::Button && event.pressed;
      });
    }
  };

} // namespace

TEST_MAIN(touch_fingers) {
  {
    // Two thumbs, rolling: each keeps its own finger from Down to Up, and nothing reaches the pointer.
    Rig rig;
    rig.down(1, 10.0);
    rig.down(2, 50.0);
    rig.move(1, 12.0);
    rig.up(1);
    rig.up(2);
    TEST_CHECK(rig.touches.size() == 5);
    TEST_CHECK(rig.touches[1].id == 2 && rig.touches[1].phase == TouchEvent::Phase::Down);
    TEST_CHECK(
        rig.touches[2].id == 1 && rig.touches[2].phase == TouchEvent::Phase::Motion && rig.touches[2].sx == 12.0
    );
    TEST_CHECK(rig.touches[3].id == 1 && rig.touches[3].phase == TouchEvent::Phase::Up && rig.touches[3].sx == 12.0);
    TEST_CHECK(rig.touches[4].id == 2 && rig.touches[4].phase == TouchEvent::Phase::Up);
    TEST_CHECK(rig.pointers.empty());
  }
  {
    // A finger elsewhere stays a pointer, also while another one types, and the receiver sees only its Down.
    Rig rig;
    rig.down(1, 10.0);
    rig.down(2, 300.0);
    rig.move(2, 310.0);
    rig.up(2);
    rig.up(1);
    TEST_CHECK(rig.presses() == 1);
    TEST_CHECK(std::ranges::count(rig.touches, 2, &TouchEvent::id) == 1);
  }
  {
    // The compositor takes the touch back (a gesture, a lock): every taken finger ends.
    Rig rig;
    rig.down(1, 10.0);
    rig.down(2, 20.0);
    WaylandSeat::handleTouchCancel(&rig.seat, nullptr);
    TEST_CHECK(std::ranges::count(rig.touches, TouchEvent::Phase::Cancel, &TouchEvent::phase) == 2);
    rig.up(1);
    TEST_CHECK(rig.touches.size() == 4);
  }
  {
    // Without a receiver a touch works as before.
    Rig rig;
    rig.seat.setTouchEventCallback({});
    rig.down(1, 10.0);
    rig.up(1);
    TEST_CHECK(rig.presses() == 1 && rig.touches.empty());
  }
  return 0;
}
