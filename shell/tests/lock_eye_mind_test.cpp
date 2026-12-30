#include "shell/auth/lock_eye_mind.h"

#include "shell/auth/auth_layout.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cmath>
#include <optional>
#include <vector>

namespace {

  // Runs the mind the way LockEye does: only when it asked to be woken. Returns how often that was.
  int runTo(LockEyeMind& mind, double& now, double until) {
    int wakes = 0;
    while (true) {
      const auto at = mind.wakeAt();
      if (!at.has_value() || *at > until) {
        now = until;
        return wakes;
      }
      TEST_CHECK(*at >= now);
      now = *at;
      mind.advance(now);
      ++wakes;
      TEST_CHECK(wakes < 100);
    }
  }

} // namespace

TEST_MAIN(lock_eye_mind) {
  {
    // Left alone it peeks three times, each at another place, and then never asks for a frame or a timer again.
    LockEyeMind mind;
    double now = 0;
    TEST_CHECK(!mind.wakeAt());
    mind.arrive(now);
    std::vector<EyePlace> places;
    double firstLeft = 0;
    for (int visit = 0; visit < 3; ++visit) {
      TEST_CHECK(!mind.pose().up && mind.wakeAt());
      runTo(mind, now, *mind.wakeAt());
      TEST_CHECK(mind.pose().up && !mind.pose().shut && mind.pose().look == EyeLook::Ahead);
      places.push_back(mind.pose().place);
      const std::uint32_t blinks = mind.pose().blinks;
      runTo(mind, now, now + 1000);
      TEST_CHECK(mind.pose().look == EyeLook::Right);
      runTo(mind, now, now + 600);
      TEST_CHECK(mind.pose().look == EyeLook::Left);
      runTo(mind, now, now + 1100);
      TEST_CHECK(!mind.pose().up && mind.pose().blinks == blinks + 1);
      firstLeft = visit == 0 ? now : firstLeft;
    }
    TEST_CHECK(places[0] != places[1] && places[1] != places[2]);
    TEST_CHECK(now > firstLeft + 60000);
    TEST_CHECK(!mind.wakeAt());
  }
  {
    // The pointer brings it up and holds its gaze; it goes when the pointer rests, and does not come straight back.
    LockEyeMind mind;
    double now = 0;
    mind.pointer(EyePlace::BottomLeft, now);
    TEST_CHECK(mind.pose().up && mind.pose().look == EyeLook::Pointer && mind.pose().place != EyePlace::BottomLeft);
    for (int i = 0; i < 100; ++i) {
      runTo(mind, now, now + 100);
      mind.pointer(std::nullopt, now);
      TEST_CHECK(mind.pose().up);
    }
    runTo(mind, now, now + 2600);
    TEST_CHECK(!mind.pose().up);
    mind.pointer(std::nullopt, now + 100);
    TEST_CHECK(!mind.pose().up);
    mind.pointer(std::nullopt, now + 5000);
    TEST_CHECK(mind.pose().up);
  }
  {
    // A password: up under the field, shut a moment later, and nothing that is typed after that changes a thing.
    LockEyeMind mind;
    double now = 0;
    mind.arrive(now);
    mind.typing(true, now);
    TEST_CHECK(mind.pose().up && mind.pose().place == EyePlace::Field && !mind.pose().shut);
    runTo(mind, now, 300);
    const EyePose shut = mind.pose();
    TEST_CHECK(shut.shut && !mind.wakeAt());
    for (int key = 0; key < 20; ++key) {
      now += 37 * key;
      mind.typing(true, now);
      mind.pointer(std::nullopt, now);
      mind.advance(now);
      TEST_CHECK(mind.pose() == shut && !mind.wakeAt());
    }
    // Wrong: the field empties, its eyes open, and it shakes its head once.
    mind.typing(false, now);
    mind.reject(now);
    TEST_CHECK(mind.pose().up && !mind.pose().shut && mind.pose().shakes == shut.shakes + 1);
    runTo(mind, now, now + 2700);
    TEST_CHECK(!mind.pose().up);
    // Right: it smiles and goes, and nothing brings it back while the lock screen leaves.
    mind.typing(true, now);
    runTo(mind, now, now + 300);
    mind.accept(now);
    TEST_CHECK(mind.pose().smile && !mind.pose().shut);
    mind.typing(false, now);
    runTo(mind, now, now + 100);
    TEST_CHECK(!mind.pose().up && mind.pose().smile && !mind.wakeAt());
    mind.pointer(std::nullopt, now + 10000);
    TEST_CHECK(!mind.pose().up);
    // The next lock starts over.
    mind.arrive(now);
    runTo(mind, now, now + 1300);
    TEST_CHECK(mind.pose().up && !mind.pose().smile);
  }
  {
    // Unlocked by a finger while it is away: it stays away.
    LockEyeMind mind;
    mind.arrive(0);
    mind.accept(10);
    TEST_CHECK(!mind.pose().up && !mind.wakeAt());
  }
  {
    // Reduce Motion: only a typed password shows it, with its eyes shut from the start and no shake.
    LockEyeMind mind;
    double now = 0;
    mind.setLimits(true, true, now);
    mind.arrive(now);
    mind.pointer(std::nullopt, now);
    TEST_CHECK(!mind.pose().up && !mind.wakeAt());
    mind.typing(true, now);
    TEST_CHECK(mind.pose().up && mind.pose().shut);
    mind.typing(false, now);
    mind.reject(now);
    TEST_CHECK(mind.pose().shakes == 0);
    runTo(mind, now, now + 3000);
    TEST_CHECK(!mind.pose().up && !mind.wakeAt());
  }
  {
    // Power saver turned on while it looks around: it goes, and comes only for a password.
    LockEyeMind mind;
    double now = 0;
    mind.arrive(now);
    runTo(mind, now, 1300);
    TEST_CHECK(mind.pose().up);
    mind.setLimits(false, false, now);
    TEST_CHECK(!mind.pose().up && !mind.wakeAt());
    mind.pointer(std::nullopt, now + 10000);
    TEST_CHECK(!mind.pose().up);
    mind.typing(true, now + 10000);
    TEST_CHECK(mind.pose().up);
    mind.hide();
    TEST_CHECK(!mind.pose().up && !mind.wakeAt());
  }

  // Every layout, size and scale: it stays on the screen, off the field and its texts, and out of the bottom corners.
  for (const AuthLayout layout : {AuthLayout::Centered, AuthLayout::Glance, AuthLayout::Split, AuthLayout::Minimal}) {
    for (const auto& [w, h] : {std::pair{1280.0F, 720.0F}, {1366.0F, 768.0F}, {1920.0F, 1200.0F}, {3440.0F, 1440.0F}}) {
      for (const float s : {1.0F, 1.25F}) {
        for (const bool message : {false, true}) {
          const AuthPlacement on = placeAuth({.layout = layout, .sw = w, .sh = h, .scale = s, .pointerMoved = true});
          const float unit = lockEyeUnit(h, s);
          const float half = 120.0F * unit;
          for (const EyePlace place :
               {EyePlace::BottomLeft, EyePlace::TopLeft, EyePlace::BottomRight, EyePlace::Field}) {
            const EyeSpot spot = lockEyeSpot(place, on, w, s, message);
            TEST_CHECK(spot.x - half > 0 && spot.x + half < w);
            if (spot.top) {
              // Above the clock block, or beside it.
              TEST_CHECK(!on.clockCentred || on.date.y > 92.0F * unit || !on.clock || layout == AuthLayout::Minimal);
              continue;
            }
            TEST_CHECK(spot.x + half < on.sessionButton.x);
            const float textBottom = on.capsule.bottom() + (28.0F + (message ? 56.0F : 0.0F)) * s;
            const bool beside = spot.x + half <= on.columnCx - 160.0F * s || spot.x - half >= on.columnCx + 120.0F * s;
            TEST_CHECK(beside || textBottom <= h - 92.0F * unit);
          }
        }
      }
    }
  }
  {
    // The on-screen keyboard has the bottom edge while it is open.
    const AuthPlacement on = placeAuth({.sw = 1280, .sh = 800, .scale = 1, .keyboardTop = 500});
    TEST_CHECK(on.keyboardTop == 500);
    TEST_CHECK(lockEyeSpot(EyePlace::Field, on, 1280, 1, false).top);
    TEST_CHECK(lockEyeSpot(EyePlace::BottomRight, on, 1280, 1, false).top);
  }

  // The pupils stay inside the visor, and point at what it looks at.
  for (const auto& [dx, dy] : {std::pair{-900.0F, -20.0F}, {10.0F, 700.0F}, {2000.0F, -2000.0F}, {0.0F, 0.0F}}) {
    const EyeGaze gaze = lockEyeGaze(dx, dy, 0.27F);
    TEST_CHECK(std::abs(gaze.x) <= 16.0F && std::abs(gaze.y) <= 9.0F && gaze.x * dx >= 0 && gaze.y * dy >= 0);
  }
  return 0;
}
