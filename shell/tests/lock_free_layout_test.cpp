#include "shell/lockscreen/lock_free_layout.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <array>

TEST_MAIN(lock_free_layout) {
  constexpr float kW = 1280.0F;
  constexpr float kH = 800.0F;
  const AuthPlacement centered = placeAuth({.sw = kW, .sh = kH, .scale = 1});
  const std::array others{AuthRect{700.0F, 500.0F, 200.0F, 100.0F}};
  const lock_free::Field field{.width = kW, .height = kH, .scale = 1.0F, .others = others};

  // A box stays where it is dropped, over the password and over another one too.
  {
    const AuthRect over{centered.columnCx - 77.0F, centered.capsule.y - 21.0F, 120.0F, 64.0F};
    TEST_CHECK(over.meets(accountArea(centered, 1)));
    TEST_CHECK(lock_free::moved(over, field).box == over);
    const AuthRect onOther{733.0F, 533.0F, 100.0F, 90.0F};
    TEST_CHECK(lock_free::moved(onOther, field).box == onOther);
  }

  // Near a line it lies on it; without guides it does not.
  {
    const AuthRect near{704.0F, 300.0F, 130.0F, 64.0F};
    const lock_free::Placed at = lock_free::moved(near, field);
    TEST_CHECK(at.box.x == 700.0F && at.x == 700.0F && at.box.y == 300.0F && !at.y);
    lock_free::Field loose = field;
    loose.loose = true;
    TEST_CHECK(lock_free::moved(near, loose).box == near);
    const lock_free::Placed wide = lock_free::sized({600.0F, 300.0F, 297.0F, 64.0F}, field);
    TEST_CHECK(wide.box.x == 600.0F && wide.box.right() == 900.0F);
  }

  // Its middle stays on the screen, and its sides do not go below the least.
  {
    const AuthRect out = lock_free::moved({-500.0F, 2000.0F, 120.0F, 64.0F}, field).box;
    TEST_CHECK(out.x == -60.0F && out.y == kH - 32.0F);
    TEST_CHECK(lock_free::sized({600.0F, 300.0F, 3.0F, -9.0F}, field).box == (AuthRect{600.0F, 300.0F, 40.0F, 40.0F}));
  }

  // The arrows' steps are the desktop's.
  {
    const AuthRect box{96.0F, 64.0F, 120.0F, 64.0F};
    TEST_CHECK(lock_free::nudged(box, 1, 0, false, false, field).x == 104.0F);
    TEST_CHECK(lock_free::nudged(box, 0, 1, true, false, field).y == 104.0F);
    TEST_CHECK(lock_free::nudged(box, -1, 1, true, true, field) == (AuthRect{96.0F, 64.0F, 80.0F, 104.0F}));
  }
  return 0;
}
