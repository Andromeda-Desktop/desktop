#include "surface/tracker_motion.h"

#include "check.h"
#include "core/animation.h"

using andromeda::TrackerMotion;

namespace {
  // Drags `distance` px over `steps` samples 8 ms apart, releases, and runs inertia until idle.
  double flingAndSettle(TrackerMotion& tracker, double distance, int steps) {
    uint32_t now = 1000;
    tracker.begin(now);
    for (int i = 0; i < steps; ++i) {
      tracker.update(distance / steps, now += 8);
    }
    tracker.end(now);
    for (int i = 0; i < 500 && tracker.phase() != TrackerMotion::Phase::Idle; ++i) {
      tracker.tick(now += 16);
    }
    return tracker.position();
  }
} // namespace

// A short fast flick and a slow drag of the same length land on different snaps: the release speed decides.
ANDROMEDA_TEST(releaseSpeedPicksTheSnap) {
  TrackerMotion fast;
  fast.setRange(0.0, 400.0);
  fast.addSnap(0.0);
  fast.addSnap(400.0);
  CHECK(flingAndSettle(fast, 100.0, 4) == 400.0);

  TrackerMotion slow;
  slow.setRange(0.0, 400.0);
  slow.addSnap(0.0);
  slow.addSnap(400.0);
  CHECK(flingAndSettle(slow, 100.0, 60) == 0.0);
}

// Dragging past the range moves the position less than the finger, and the release still rests inside the range.
ANDROMEDA_TEST(overscrollRubberBandsAndSettlesInRange) {
  TrackerMotion tracker;
  tracker.setRange(0.0, 400.0);
  uint32_t now = 1000;
  tracker.begin(now);
  for (int i = 0; i < 50; ++i) {
    tracker.update(-10.0, now += 16);
  }
  CHECK(tracker.position() < 0.0 && tracker.position() > -TrackerMotion::kOverscrollPx);
  tracker.end(now += 200);
  for (int i = 0; i < 500 && tracker.phase() != TrackerMotion::Phase::Idle; ++i) {
    tracker.tick(now += 16);
  }
  CHECK(tracker.position() == 0.0);

  const auto events = tracker.takeEvents();
  CHECK(events.size() == 3);
  CHECK(events[0].kind == TrackerMotion::Event::Kind::Interacting);
  CHECK(events[1].kind == TrackerMotion::Event::Kind::Inertia && events[1].position == 0.0);
  CHECK(events[2].kind == TrackerMotion::Event::Kind::Idle);
}

// The frame after a rest samples the vblank before the release: it moves nothing, and the settle then runs in frames.
ANDROMEDA_TEST(releaseAfterARestDoesNotJump) {
  andromeda::AnimatedValue::setStallClamp(true);
  TrackerMotion tracker;
  tracker.setRange(0.0, 400.0);
  tracker.addSnap(0.0);
  tracker.addSnap(400.0);
  tracker.begin(1000);
  tracker.update(120.0, 1010);
  tracker.update(130.0, 1020);
  tracker.end(1520);
  CHECK(tracker.position() == 250.0);

  CHECK(tracker.tick(1515.0));
  CHECK(tracker.phase() == TrackerMotion::Phase::Inertia);
  CHECK(tracker.position() == 250.0);

  double last = tracker.position();
  double now = 1515.0;
  int frames = 0;
  for (; frames < 500 && tracker.phase() != TrackerMotion::Phase::Idle; ++frames) {
    tracker.tick(now += 1000.0 / 60.0);
    CHECK(tracker.position() - last < 60.0);
    last = tracker.position();
  }
  CHECK(frames > 5);
  CHECK(tracker.position() == 400.0);
  andromeda::AnimatedValue::setStallClamp(false);
}

// A second move_to during the settle bends the motion: it keeps the speed and does not hold a frame.
ANDROMEDA_TEST(moveToKeepsTheMotionGoing) {
  TrackerMotion tracker;
  tracker.setRange(0.0, 400.0);
  const desk::motion::SpringConfig spring{.damping = 1.0, .stiffness = 400.0};
  tracker.moveTo(400.0, spring, 1000);
  double now = 1000.0;
  tracker.tick(now);
  for (int i = 0; i < 4; ++i) {
    tracker.tick(now += 16.0);
  }
  const double before = tracker.position();
  CHECK(before > 0.0 && before < 400.0);
  tracker.moveTo(0.0, spring, static_cast<uint32_t>(now) + 10);
  CHECK(tracker.position() == before);
  tracker.tick(now += 16.0);
  CHECK(tracker.position() > before);
}

int main(){ return RUN_TESTS(); }
