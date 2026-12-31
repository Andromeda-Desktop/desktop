#include "render/animation/animation_manager.h"
#include "render/animation/motion_service.h"
#include "ui/style.h"
#include "tests/test_main.h"

#include <chrono>
#include <cmath>
#include <iostream>

namespace {

  bool check(bool cond, const char* msg) {
    if (!cond) {
      std::cerr << "FAIL: " << msg << '\n';
    }
    return cond;
  }

  bool nearlyEqual(float a, float b) { return std::fabs(a - b) < 0.0001F; }

  void resetMotion() {
    auto& motion = MotionService::instance();
    motion.setSpeed(1.0F);
    motion.setEnabled(true);
  }

} // namespace

TEST_MAIN(animation_manager) {
  bool ok = true;
  resetMotion();

  {
    AnimationManager manager;
    MotionService::instance().setEnabled(false);

    float value = 0.0F;
    bool completed = false;
    const desk::motion::SpringConfig spring{.damping = 0.8, .stiffness = 342.0};
    const auto id = manager.animateSpatial(
        0.0F, 10.0F, spring, [&value](float v) { value = v; }, [&completed]() { completed = true; }
    );

    ok &= check(nearlyEqual(value, 10.0F), "motion off: setter did not run at once");
    ok &= check(id != 0 && !completed && manager.hasActive(), "motion off: completion must wait for the next tick");
    manager.tick(0.0F);
    ok &= check(completed && !manager.hasActive(), "motion off: completion did not run on the next tick");

    // A callback that stores its own id must not be overwritten by the caller's assignment.
    AnimationManager::Id slot = 0;
    completed = false;
    slot = manager.animateSpring(0.0F, 10.0F, spring, {}, [&] {
      slot = 0;
      completed = true;
    });
    ok &= check(slot != 0 && !completed, "motion off: the id was overwritten by an inline callback");
    manager.tick(0.0F);
    ok &= check(slot == 0 && completed, "motion off: the callback did not clear its id");
  }

  resetMotion();

  {
    AnimationManager manager;

    float value = 0.0F;
    bool completed = false;
    const desk::motion::SpringConfig spring{.damping = 0.8, .stiffness = 342.0};
    const auto id = manager.animateSpring(
        0.0F, 10.0F, spring, [&value](float v) { value = v; }, [&completed]() { completed = true; }
    );

    ok &= check(id != 0, "normal animation did not start");

    MotionService::instance().setEnabled(false);

    ok &= check(nearlyEqual(value, 10.0F), "active animation did not snap when motion was disabled");
    ok &= check(!completed, "active animation completion ran synchronously when motion was disabled");
    ok &= check(manager.hasActive(), "active animation did not remain pending for async completion");

    manager.tick(0.0F);

    ok &= check(completed, "active animation completion did not run after reduced-motion snap");
  }

  resetMotion();

  {
    AnimationManager manager;
    MotionService::instance().setEnabled(false);

    float value = -1.0F;
    bool completed = false;
    const auto id = manager.animateTimer(
        1.0F, 0.0F, 1000.0F, Easing::Linear, [&value](float v) { value = v; }, [&completed]() { completed = true; }
    );

    ok &= check(id != 0, "timer animation did not start while motion was disabled");
    ok &= check(nearlyEqual(value, -1.0F), "timer animation snapped when motion was disabled");

    manager.tick(0.0F);

    ok &= check(!completed, "timer animation completed early while motion was disabled");
    ok &= check(manager.hasActive(), "timer animation was removed early while motion was disabled");
    manager.cancel(id);
  }

  resetMotion();

  {
    // Progress gate: fires after the driver passes the fraction, not at a fixed time, and only once.
    AnimationManager manager;
    const desk::motion::SpringConfig spring{.damping = 0.8, .stiffness = 342.0};
    float value = 0.0F;
    int passed = 0;
    float valueAtPass = -1.0F;
    const auto t0 = std::chrono::steady_clock::now();
    manager.animateGated(
        0.0F, 100.0F, spring, [&value](float v) { value = v; }, 0.35F,
        [&] {
          ++passed;
          valueAtPass = value;
        },
        {}, nullptr, 0.0F, Unit::Px
    );
    for (int i = 1; i <= 200 && manager.hasActive(); ++i) {
      manager.tickAt(t0 + std::chrono::milliseconds(16 * i));
      ok &= check(passed == 0 || valueAtPass >= 35.0F, "gate fired before the fraction of travel");
    }
    ok &= check(passed == 1, "gate did not fire exactly once");
    ok &= check(nearlyEqual(value, 100.0F), "gated spring did not settle on its target");
  }

  {
    // Stagger: stagger_ms apart, the sixth and later start together; the first child moves on the first step.
    ok &= check(nearlyEqual(AnimationManager::staggerDelayMs(0), 0.0F), "first child delayed");
    ok &= check(
        nearlyEqual(AnimationManager::staggerDelayMs(2), 2.0F * static_cast<float>(Tokens::motionStaggerMs)),
        "stagger not stagger_ms apart"
    );
    ok &= check(
        nearlyEqual(AnimationManager::staggerDelayMs(5), AnimationManager::staggerDelayMs(40)),
        "children after the sixth did not start with the sixth"
    );
    AnimationManager manager;
    const desk::motion::SpringConfig spring{.damping = 0.8, .stiffness = 342.0};
    float first = 0.0F;
    float last = 0.0F;
    const auto t0 = std::chrono::steady_clock::now();
    manager.animateStaggered(0, 0.0F, 1.0F, spring, [&first](float v) { first = v; });
    manager.animateStaggered(5, 0.0F, 1.0F, spring, [&last](float v) { last = v; });
    manager.tickAt(t0 + std::chrono::milliseconds(16));
    ok &= check(first > 0.0F, "first staggered child did not start");
    ok &= check(nearlyEqual(last, 0.0F), "sixth staggered child started early");
    manager.tickAt(t0 + std::chrono::milliseconds(66));
    manager.tickAt(t0 + std::chrono::milliseconds(116));
    manager.tickAt(t0 + std::chrono::milliseconds(166));
    ok &= check(last > 0.0F, "sixth staggered child never started");
    manager.cancelAll();
  }

  {
    // Reduced motion: a spatial spring jumps (no bounce, no stagger); an effect spring still runs.
    AnimationManager manager;
    MotionService::instance().setReduced(true);
    const desk::motion::SpringConfig spring{.damping = 0.8, .stiffness = 342.0};
    float pos = 0.0F;
    float fade = 0.0F;
    manager.animateSpatial(0.0F, 50.0F, spring, [&pos](float v) { pos = v; });
    ok &= check(nearlyEqual(pos, 50.0F), "reduced motion: spatial spring did not jump");
    for (const Threshold unit : {Threshold(Unit::Px), Threshold(Unit::Scale), Threshold::px(100.0F)}) {
      float sprung = 0.0F;
      float driven = 0.0F;
      manager.animateSpring(0.0F, 1.0F, spring, [&sprung](float v) { sprung = v; }, {}, nullptr, 0.0F, unit);
      manager.drive(0, 0.0F, 1.0F, spring, [&driven](float v) { driven = v; }, {}, nullptr, 0.0F, unit);
      ok &= check(sprung == 1.0F && driven == 1.0F, "reduced motion: a spring that moves something ran");
    }
    float released = 0.0F;
    manager.drive(0, 0.0F, 50.0F, spring, [&released](float v) { released = v; }, {}, nullptr, 0.0F, Threshold::release());
    ok &= check(released == 0.0F && manager.hasActive(), "reduced motion: a released gesture did not settle");
    manager.cancelAll();
    manager.animateSpring(0.0F, 1.0F, spring, [&fade](float v) { fade = v; });
    manager.tickAt(std::chrono::steady_clock::now() + std::chrono::milliseconds(16));
    ok &= check(fade < 1.0F, "reduced motion: effect spring should still crossfade");
    float stagger = -1.0F;
    manager.animateStaggered(5, 0.0F, 1.0F, spring, [&stagger](float v) { stagger = v; });
    manager.tickAt(std::chrono::steady_clock::now() + std::chrono::milliseconds(16));
    ok &= check(stagger > 0.0F, "reduced motion: stagger delayed");
    manager.cancelAll();
    MotionService::instance().setReduced(false);
  }

  {
    // Turning reduced motion on ends the movement that runs and leaves the fades.
    AnimationManager manager;
    const desk::motion::SpringConfig spring{.damping = 0.8, .stiffness = 342.0};
    float pos = 0.0F;
    float fade = 0.0F;
    bool landed = false;
    const auto t0 = std::chrono::steady_clock::now();
    manager.animateSpring(0.0F, 50.0F, spring, [&pos](float v) { pos = v; }, [&landed] { landed = true; }, nullptr, 0.0F, Unit::Px);
    manager.animateSpring(0.0F, 1.0F, spring, [&fade](float v) { fade = v; });
    manager.tickAt(t0 + std::chrono::milliseconds(16));
    ok &= check(pos < 50.0F, "the spring ended before reduced motion was on");
    MotionService::instance().setReduced(true);
    ok &= check(pos == 50.0F && fade < 1.0F, "reduced motion did not end the running movement alone");
    manager.tickAt(t0 + std::chrono::milliseconds(32));
    ok &= check(landed && fade < 1.0F, "the ended movement did not report its end");
    manager.cancelAll();
    MotionService::instance().setReduced(false);
  }

  // What comes and goes travels at full strength; with reduced motion it fades and never leaves its place.
  for (const bool reduced : {false, true}) {
    AnimationManager manager;
    MotionService::instance().setReduced(reduced);
    const desk::motion::SpringConfig spring{.damping = 0.8, .stiffness = 342.0};
    MotionService::Reveal pose = MotionService::instance().reveal(1.0F);
    const auto start = std::chrono::steady_clock::now();
    const auto show = [&pose](float v) { pose = MotionService::instance().reveal(v); };
    manager.driveReveal(0, 1.0F, false, spring, 32.0F, show);
    manager.tickAt(start + std::chrono::milliseconds(16));
    manager.tickAt(start + std::chrono::milliseconds(48));
    if (reduced) {
      ok &= check(pose.away == 0.0F && pose.opacity > 0.0F && pose.opacity < 1.0F, "reduced reveal did not fade");
    } else {
      ok &= check(pose.opacity == 1.0F && pose.away > 0.0F && pose.away < 1.0F, "reveal did not travel");
    }
    for (int i = 0; i < 60; ++i) {
      manager.tickAt(start + std::chrono::milliseconds(64 + 16 * i));
    }
    ok &= check(reduced ? pose.opacity == 0.0F : pose.away == 1.0F, "reveal did not end hidden");
    ok &= check(!manager.hasActive(), "reveal kept running");
    MotionService::instance().setReduced(false);
  }

  {
    // Idle threshold: a spring stops at 0.5 px of its target and lands exactly on it.
    AnimationManager manager;
    const desk::motion::SpringConfig spring{.damping = 0.8, .stiffness = 584.0};
    float value = 0.0F;
    bool done = false;
    const auto t0 = std::chrono::steady_clock::now();
    manager.animateSpring(0.0F, 100.0F, spring, [&value](float v) { value = v; }, [&done] { done = true; }, nullptr, 0.0F, Unit::Px);
    for (int i = 1; i <= 100 && !done; ++i) {
      manager.tickAt(t0 + std::chrono::milliseconds(16 * i));
    }
    ok &= check(manager.hasActive() == false && value == 100.0F, "spring did not land exactly on its target");
  }

  {
    // Retarget, never restart: a second drive in flight keeps value and velocity (no jump back to `from`).
    AnimationManager manager;
    const desk::motion::SpringConfig spring{.damping = 0.8, .stiffness = 584.0};
    float value = 0.0F;
    const auto t0 = std::chrono::steady_clock::now();
    auto id = manager.drive(0, 0.0F, 1.0F, spring, [&value](float v) { value = v; });
    manager.tickAt(t0 + std::chrono::milliseconds(50));
    manager.tickAt(t0 + std::chrono::milliseconds(100));
    const float before = value;
    const float speed = manager.velocity(id);
    const auto again = manager.drive(id, 1.0F, 0.0F, spring, [&value](float v) { value = v; });
    ok &= check(again == id, "drive started a new spring instead of retargeting");
    ok &= check(nearlyEqual(manager.velocity(id), speed), "retarget lost the velocity");
    manager.tickAt(t0 + std::chrono::milliseconds(104));
    ok &= check(std::fabs(value - before) < 0.1F, "retarget jumped");
    manager.cancelAll();
  }

  {
    // A gate callback that cancels its animation stops that animation's completion in the same tick.
    AnimationManager manager;
    const desk::motion::SpringConfig spring{.damping = 0.8, .stiffness = 584.0};
    bool completed = false;
    AnimationManager::Id id = 0;
    id = manager.animateGated(
        0.0F, 0.0F, spring, {}, 0.0F, [&] { manager.cancel(id); }, [&completed] { completed = true; }
    );
    manager.tickAt(std::chrono::steady_clock::now());
    ok &= check(!completed, "completion ran after its gate cancelled the animation");
  }

  {
    // Cancel scope: a callback's cancel or drive on another animation never blocks a finished one.
    AnimationManager manager;
    const desk::motion::SpringConfig spring{.damping = 0.8, .stiffness = 584.0};
    int ownerA = 0;
    int ownerB = 0;
    int ownerD = 0;
    bool bDone = false;
    bool dRan = false;
    AnimationManager::Id b = 0;
    AnimationManager::Id d = 0;
    manager.animateSpring(0.0F, 0.0F, spring, {}, [&] {
      manager.drive(b, 1.0F, 0.0F, spring, {});
      manager.cancelForOwner(&ownerA);
      manager.cancel(d);
      manager.tickAt(std::chrono::steady_clock::now());
    }, &ownerA);
    b = manager.animateSpring(0.0F, 0.0F, spring, {}, [&bDone] { bDone = true; }, &ownerB);
    d = manager.animateSpring(0.0F, 0.0F, spring, {}, [&dRan] { dRan = true; }, &ownerD);
    manager.tickAt(std::chrono::steady_clock::now());
    ok &= check(bDone, "a stale drive or a cancel of another owner blocked a finished animation");
    ok &= check(!dRan, "a cancelled animation still completed after a nested tick");
    manager.cancelAll();
  }

  {
    // A setter that destroys another animation's target (its node's destructor cancels) stops that animation's
    // setter at once, and a setter that starts animations leaves the rest of the tick intact.
    AnimationManager manager;
    const desk::motion::SpringConfig spring{.damping = 1.0, .stiffness = 100.0};
    int ownerB = 0;
    int bAfterCancel = 0;
    bool bCancelled = false;
    int cSteps = 0;
    manager.animateSpring(0.0F, 1.0F, spring, [&](float) {
      if (!bCancelled) {
        bCancelled = true;
        manager.cancelForOwner(&ownerB);
        for (int i = 0; i < 64; ++i) {
          manager.animateSpring(0.0F, 1.0F, spring, [](float) {});
        }
      }
    });
    manager.animateSpring(0.0F, 1.0F, spring, [&](float) { bAfterCancel += bCancelled ? 1 : 0; }, {}, &ownerB);
    manager.animateSpring(0.0F, 1.0F, spring, [&cSteps](float) { ++cSteps; });
    const auto t0 = std::chrono::steady_clock::now();
    manager.tickAt(t0 + std::chrono::milliseconds(16));
    manager.tickAt(t0 + std::chrono::milliseconds(32));
    ok &= check(bAfterCancel == 0, "a cancelled animation's setter ran after a setter cancelled it");
    ok &= check(cSteps == 2, "a setter's cancel or start skipped another animation's step");
    manager.cancelAll();
  }

  {
    // A stall counts as 50 ms: one huge step does not jump to the target.
    AnimationManager manager;
    const desk::motion::SpringConfig spring{.damping = 1.0, .stiffness = 100.0};
    float value = 0.0F;
    const auto t0 = std::chrono::steady_clock::now();
    manager.animateSpring(0.0F, 100.0F, spring, [&value](float v) { value = v; });
    manager.tickAt(t0 + std::chrono::seconds(10));
    ok &= check(value < 50.0F, "dt was not clamped after a stall");
    manager.cancelAll();
  }

  {
    // Frame clock: a spring started between frames steps by the frame delta, even when frame times lag now().
    AnimationManager manager;
    const desk::motion::SpringConfig spring{.damping = 1.0, .stiffness = 100.0};
    const auto f0 = std::chrono::steady_clock::now() - std::chrono::milliseconds(100);
    manager.tickAt(f0);
    float value = 0.0F;
    manager.animateSpring(0.0F, 100.0F, spring, [&value](float v) { value = v; });
    manager.tickAt(f0 + std::chrono::milliseconds(16));
    desk::motion::Spring expected(0.0, 100.0, spring);
    ok &= check(
        std::fabs(value - static_cast<float>(expected.step(0.016))) < 0.01F, "spring did not step by the frame delta"
    );
    manager.cancelAll();
  }

  {
    // Two surfaces share one manager: an earlier frame time from the second one neither steps back nor twice.
    AnimationManager manager;
    const desk::motion::SpringConfig spring{.damping = 1.0, .stiffness = 100.0};
    const auto f0 = std::chrono::steady_clock::now();
    manager.tickAt(f0);
    float value = 0.0F;
    manager.animateSpring(0.0F, 100.0F, spring, [&value](float v) { value = v; });
    manager.tickAt(f0 + std::chrono::milliseconds(16));
    manager.tickAt(f0 + std::chrono::milliseconds(8));
    manager.tickAt(f0 + std::chrono::milliseconds(16));
    desk::motion::Spring expected(0.0, 100.0, spring);
    ok &= check(
        std::fabs(value - static_cast<float>(expected.step(0.016))) < 0.01F, "an earlier frame time stepped the spring"
    );
    manager.cancelAll();
  }

  {
    // A stall counts as 50 ms for a duration tween too: it does not jump to its end.
    AnimationManager manager;
    const auto f0 = std::chrono::steady_clock::now();
    manager.tickAt(f0);
    float value = 0.0F;
    manager.animateTimer(0.0F, 1000.0F, 1000.0F, Easing::Linear, [&value](float v) { value = v; });
    manager.tickAt(f0 + std::chrono::milliseconds(16));
    manager.tickAt(f0 + std::chrono::seconds(10));
    ok &= check(std::fabs(value - 66.0F) < 0.5F, "tween dt was not clamped after a stall");
    manager.cancelAll();
  }

  {
    // Slow frames (a busy machine) drop frames but keep time: a 1 s tween at 10 fps ends after 1 s.
    AnimationManager manager;
    const auto f0 = std::chrono::steady_clock::now();
    manager.tickAt(f0);
    float value = 0.0F;
    bool completed = false;
    manager.animateTimer(
        0.0F, 1000.0F, 1000.0F, Easing::Linear, [&value](float v) { value = v; }, [&completed] { completed = true; }
    );
    manager.tickAt(f0 + std::chrono::milliseconds(16));
    for (int i = 1; i <= 5; ++i) {
      manager.tickAt(f0 + std::chrono::milliseconds(16 + (100 * i)));
    }
    ok &= check(std::fabs(value - 516.0F) < 0.5F, "slow frames played the tween in slow motion");
    for (int i = 6; i <= 10; ++i) {
      manager.tickAt(f0 + std::chrono::milliseconds(16 + (100 * i)));
    }
    ok &= check(completed && std::fabs(value - 1000.0F) < 0.5F, "a 1 s tween at 10 fps did not end after 1 s");
    manager.cancelAll();
  }

  {
    // A spring started while a frame is prepared moves in that frame; the next tick adds one frame, not two.
    AnimationManager manager;
    const desk::motion::SpringConfig spring{.damping = 1.0, .stiffness = 100.0};
    const auto f0 = std::chrono::steady_clock::now();
    manager.tickAt(f0);
    float value = 0.0F;
    float late = 0.0F;
    int completed = 0;
    manager.animateSpring(0.0F, 100.0F, spring, [&value](float v) { value = v; }, [&completed] { ++completed; });
    manager.animateStaggered(3, 0.0F, 100.0F, spring, [&late](float v) { late = v; });
    manager.stepNew(f0 + std::chrono::milliseconds(5));
    manager.stepNew(f0 + std::chrono::milliseconds(6));
    desk::motion::Spring expected(0.0, 100.0, spring);
    ok &= check(
        std::fabs(value - static_cast<float>(expected.step(1.0 / 60.0))) < 0.01F, "a new spring did not move in its frame"
    );
    ok &= check(late == 0.0F, "a staggered spring moved before its delay");
    manager.tickAt(f0 + std::chrono::milliseconds(16));
    ok &= check(
        std::fabs(value - static_cast<float>(expected.step(0.016))) < 0.01F, "the tick after a first step was not one frame"
    );
    // A travel under the threshold settles in its first step: the completion still runs once, on the tick.
    manager.cancelAll();
    manager.animateSpring(0.0F, 0.0001F, spring, {}, [&completed] { ++completed; });
    manager.stepNew(f0 + std::chrono::milliseconds(20));
    ok &= check(completed == 0 && manager.hasActive(), "a first step ran a completion");
    manager.tickAt(f0 + std::chrono::milliseconds(32));
    ok &= check(completed == 1 && !manager.hasActive(), "a spring settled in its first step lost its completion");
  }

  resetMotion();
  resetMotion();
  {
    // Motion goes off in the middle of a popover's change of face: the setter of its width starts the new face and
    // drops the old one.
    AnimationManager manager;
    const desk::motion::SpringConfig spring{.damping = 0.8, .stiffness = 342.0};
    int started = 0;
    int dropped = 0;
    float last = 0.0F;
    AnimationManager::Id leaving = 0;
    bool faced = false;
    (void)manager.animateSpring(0.0F, 100.0F, spring, [&](float) {
      manager.cancel(leaving);
      for (int i = 0; i < 100 && !faced; ++i) {
        (void)manager.animateSpring(0.0F, 1.0F, spring, {}, [&started] { ++started; });
      }
      faced = true;
    });
    leaving = manager.animateSpring(1.0F, 0.0F, spring, [&](float) { ++dropped; }, [&] { ++dropped; });
    (void)manager.animateSpring(0.0F, 10.0F, spring, [&](float v) { last = v; });
    MotionService::instance().setEnabled(false);
    ok &= check(dropped == 0, "motion off: an animation cancelled by an earlier setter still ran");
    ok &= check(nearlyEqual(last, 10.0F), "motion off: the animation after a cancelled one did not reach its end");
    manager.tick(0.0F);
    ok &= check(started == 100 && !manager.hasActive(), "motion off: what a setter started did not complete");
  }

  resetMotion();
  return ok ? 0 : 1;
}
