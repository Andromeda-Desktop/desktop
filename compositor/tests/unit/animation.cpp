#include "core/animation.h"

#include "check.h"

#include <cmath>

namespace {
  void
  checkColorNear(const std::array<float, 4>& actual, const std::array<float, 4>& expected, float tolerance = 0.00001F) {
    for (std::size_t channel = 0; channel < actual.size(); ++channel) {
      CHECK(std::abs(actual[channel] - expected[channel]) < tolerance);
    }
  }

  void checkShaderSeed(const std::array<float, 4>& seed) {
    for (const float channel : seed) {
      CHECK(std::isfinite(channel));
      CHECK(channel >= 0.0F);
      CHECK(channel < 1.0F);
    }
  }
} // namespace

ANDROMEDA_TEST(curveParserAcceptsCanonicalFiniteForms) {
  const auto bezier = andromeda::CurveRegistry::parse("0.1, 0.2, 0.3, 1.0");
  CHECK(bezier.has_value());
  if (bezier) {
    CHECK(bezier->easing == andromeda::Easing::CustomBezier);
    CHECK_EQ(bezier->bezier.x1, 0.1);
    CHECK_EQ(bezier->bezier.y2, 1.0);
  }

  const auto spring = andromeda::CurveRegistry::parse("spring: 0.5, 200");
  CHECK(spring.has_value());
  if (spring) {
    CHECK(spring->easing == andromeda::Easing::Spring);
    CHECK_EQ(spring->spring.damping, 0.5);
    CHECK_EQ(spring->spring.stiffness, 200.0);
  }
}

ANDROMEDA_TEST(curveParserRejectsNonFiniteAndTrailingValues) {
  CHECK(!andromeda::CurveRegistry::parse("nan, 0.2, 0.3, 1.0").has_value());
  CHECK(!andromeda::CurveRegistry::parse("1.1, 0.2, 0.3, 1.0").has_value());
  CHECK(!andromeda::CurveRegistry::parse("0.1, 0.2, 0.3, 1.0 trailing").has_value());
  CHECK(!andromeda::CurveRegistry::parse("spring: nan, 200").has_value());
  CHECK(!andromeda::CurveRegistry::parse("spring: 0.5, 200 trailing").has_value());
}

ANDROMEDA_TEST(animatedValueReachesItsTargetOnTheConfiguredTimeline) {
  andromeda::AnimatedValue value{10.0};
  value.retarget(20.0, 100, andromeda::Easing::Linear);

  CHECK(value.tick(1000));
  CHECK_EQ(value.current(), 10.0);
  CHECK(value.animating());

  CHECK(value.tick(1050));
  CHECK(std::abs(value.current() - 15.0) < 0.0001);
  CHECK(value.animating());

  CHECK(value.tick(1100));
  CHECK_EQ(value.current(), 20.0);
  CHECK(!value.animating());
}

ANDROMEDA_TEST(monotonicEasingPreservesSafeCurvesAndProjectsOvershootAcrossTheFullTimeline) {
  const andromeda::AnimationCurve ordinary{
      .easing = andromeda::Easing::CustomBezier,
      .bezier = {.x1 = 0.25, .y1 = 0.46, .x2 = 0.35, .y2 = 1.0},
  };
  const andromeda::MonotonicEasing ordinaryMotion{ordinary};
  for (int step = 0; step <= 20; ++step) {
    const double linear = static_cast<double>(step) / 20.0;
    CHECK(std::abs(ordinaryMotion.value(linear) - andromeda::evaluateCurve(ordinary, linear)) < 0.000001);
  }

  const andromeda::AnimationCurve snappy{.easing = andromeda::Easing::Snappy};
  const andromeda::MonotonicEasing safeMotion{snappy};
  double previous = 0.0;
  for (int step = 0; step <= 100; ++step) {
    const double linear = static_cast<double>(step) / 100.0;
    const double progress = safeMotion.value(linear);
    CHECK(progress >= previous);
    CHECK(progress >= 0.0);
    CHECK(progress <= 1.0);
    if (step < 100) {
      CHECK(progress < 1.0);
    }
    previous = progress;
  }
  CHECK(safeMotion.value(0.75) < safeMotion.value(1.0));
}

ANDROMEDA_TEST(monotonicEasingBoundsReversingPresets) {
  for (const andromeda::Easing easing : {
           andromeda::Easing::EaseInBack,
           andromeda::Easing::EaseOutBack,
           andromeda::Easing::EaseInOutBack,
           andromeda::Easing::EaseInElastic,
           andromeda::Easing::EaseOutElastic,
           andromeda::Easing::EaseInOutElastic,
           andromeda::Easing::EaseInBounce,
           andromeda::Easing::EaseOutBounce,
           andromeda::Easing::EaseInOutBounce,
           andromeda::Easing::Spring,
       }) {
    const andromeda::MonotonicEasing motion{andromeda::AnimationCurve{.easing = easing}};
    double previous = 0.0;
    for (int step = 0; step <= 200; ++step) {
      const double progress = motion.value(static_cast<double>(step) / 200.0);
      CHECK(progress >= previous);
      CHECK(progress >= 0.0);
      CHECK(progress <= 1.0);
      previous = progress;
    }
    CHECK_EQ(motion.value(0.0), 0.0);
    CHECK_EQ(motion.value(1.0), 1.0);
  }
}

ANDROMEDA_TEST(animationTransitionIdentityIsStableAndRefreshesOnRetarget) {
  andromeda::AnimatedValue value{10.0};
  CHECK_EQ(value.transitionId(), uint64_t{0});

  value.retarget(20.0, 100, andromeda::Easing::Linear);
  const uint64_t firstId = value.transitionId();
  const auto firstSeed = value.shaderSeed();
  CHECK(firstId != 0);
  checkShaderSeed(firstSeed);

  CHECK(value.tick(1000));
  CHECK(value.tick(1050));
  value.translate(2.0);
  value.snap(value.current());
  CHECK_EQ(value.transitionId(), firstId);
  CHECK(value.shaderSeed() == firstSeed);

  value.retarget(value.current(), 100, andromeda::Easing::Linear);
  CHECK(value.transitionId() != firstId);
  CHECK(value.shaderSeed() != firstSeed);
  checkShaderSeed(value.shaderSeed());

  const uint64_t retargetId = value.transitionId();
  const auto retargetSeed = value.shaderSeed();
  value.settleSpring(value.current(), andromeda::SpringConfig{}, 1.0);
  CHECK(value.transitionId() != retargetId);
  CHECK(value.shaderSeed() != retargetSeed);
  checkShaderSeed(value.shaderSeed());

  andromeda::AnimatedValue otherValue;
  andromeda::AnimatedColor otherColor;
  otherValue.retarget(1.0, 100);
  otherColor.retarget({1.0F, 1.0F, 1.0F, 1.0F}, 100);
  CHECK(otherValue.transitionId() != value.transitionId());
  CHECK(otherColor.transitionId() != value.transitionId());
  CHECK(otherColor.transitionId() != otherValue.transitionId());
}

ANDROMEDA_TEST(okLabConversionRoundTripsSrgbColor) {
  const std::array<float, 4> source{0.12F, 0.48F, 0.9F, 0.35F};
  const andromeda::OkLab converted = andromeda::srgbToOkLab(source);
  const std::array<float, 4> roundTrip = andromeda::okLabToSrgb(converted, source[3]);

  checkColorNear(roundTrip, source);
}

ANDROMEDA_TEST(springSettleStartsFromTheReleaseVelocityAndStops) {
  const andromeda::SpringConfig spring{.damping = 1.0, .stiffness = 1000.0, .mass = 1.0};
  // Settling back onto the row it came from still has to move: the release velocity carries it past the target
  // before the spring pulls it back.
  andromeda::AnimatedValue value;
  value.snap(0.3);
  value.settleSpring(0.3, spring, 4.0);
  CHECK(value.tick(1000));
  CHECK_EQ(value.current(), 0.3);
  CHECK(value.animating());
  CHECK(value.tick(1016));
  CHECK(value.current() > 0.3);
  CHECK(value.tick(2000));
  CHECK_EQ(value.current(), 0.3);
  CHECK(!value.animating());

  // A settle with no velocity left still lands on the new row rather than snapping to it.
  value.settleSpring(1.0, spring, 0.0);
  CHECK(value.tick(2000));
  CHECK_EQ(value.current(), 0.3);
  CHECK(value.tick(2016));
  CHECK(value.current() > 0.3);
  CHECK(value.current() < 1.0);
  CHECK(value.tick(3000));
  CHECK_EQ(value.current(), 1.0);
  CHECK(!value.animating());

  // Renumbering the rows underneath a running settle moves the whole motion, not just the target.
  value.settleSpring(2.0, spring, 0.0);
  CHECK(value.tick(3000));
  value.translate(-1.0);
  CHECK_EQ(value.target(), 1.0);
  CHECK_EQ(value.current(), 0.0);
}

ANDROMEDA_TEST(animatedValueReportsItsCurvesSpeed) {
  andromeda::AnimatedValue value;
  value.retarget(100.0, 1000, andromeda::Easing::Linear);
  CHECK(value.tick(1000));
  CHECK(value.tick(1500));
  CHECK(std::abs(value.velocity() - 100.0) < 0.5);
}

ANDROMEDA_TEST(steeredSpringContinuesOnTheNextFrame) {
  const andromeda::SpringConfig spring{.damping = 1.0, .stiffness = 900.0, .mass = 1.0};
  andromeda::AnimatedValue value;
  value.settleSpring(1000.0, spring);
  CHECK(value.tick(1000));
  CHECK(value.tick(1050));
  const double position = value.current();
  const double speed = value.velocity();

  // A retarget between frames keeps value and speed and moves a whole frame on the next tick: no held frame.
  value.steerSpring(2000.0, spring);
  CHECK(value.tick(1058));
  const double moved = (value.current() - position) / 0.008;
  CHECK(moved > speed);
  CHECK(value.tick(5000));
  CHECK_EQ(value.current(), 2000.0);

  // A value at rest starts from rest on its first tick.
  value.steerSpring(0.0, spring);
  CHECK(value.tick(6000));
  CHECK_EQ(value.current(), 2000.0);
}

ANDROMEDA_TEST(twoSteersAfterAnIdleStartFromTheNextFrame) {
  const andromeda::SpringConfig spring{.damping = 1.0, .stiffness = 900.0, .mass = 1.0};
  andromeda::AnimatedValue value;
  value.settleSpring(1000.0, spring);
  CHECK(value.tick(1000));
  CHECK(value.tick(5000));
  CHECK(!value.animating());

  // Long after it settled, two steers before one frame (a target that changes twice in one event) start at that frame.
  value.steerSpring(2000.0, spring);
  value.steerSpring(3000.0, spring);
  CHECK(value.tick(60000));
  CHECK(value.tick(60008));
  CHECK(value.current() - 1000.0 < 200.0);

  // A snap forgets the clock too.
  value.snap(0.0);
  value.steerSpring(1000.0, spring);
  value.steerSpring(500.0, spring);
  CHECK(value.tick(90000));
  CHECK(value.tick(90008));
  CHECK(value.current() < 100.0);
}

ANDROMEDA_TEST(aStallMovesTheSpringByOneLongFrame) {
  const andromeda::SpringConfig spring{.damping = 1.0, .stiffness = 400.0, .mass = 1.0};
  andromeda::AnimatedValue::setStallClamp(true);
  andromeda::AnimatedValue stalled;
  andromeda::AnimatedValue steady;
  for (andromeda::AnimatedValue* value : {&stalled, &steady}) {
    value->settleSpring(1000.0, spring);
    CHECK(value->tick(1000));
    CHECK(value->tick(1016));
  }
  // 2 s without a frame advance it by 50 ms, as a 50 ms frame would.
  CHECK(stalled.tick(3016));
  CHECK(steady.tick(1066));
  CHECK(std::abs(stalled.current() - steady.current()) < 1e-9);
  CHECK(stalled.current() < 900.0);

  // A stepped test clock lands whole.
  andromeda::AnimatedValue::setStallClamp(false);
  CHECK(stalled.tick(10000));
  CHECK_EQ(stalled.current(), 1000.0);
}

ANDROMEDA_TEST(slowFramesKeepTheSpringOnTime) {
  const andromeda::SpringConfig spring{.damping = 1.0, .stiffness = 400.0, .mass = 1.0};
  andromeda::AnimatedValue::setStallClamp(true);
  andromeda::AnimatedValue slow;
  andromeda::AnimatedValue steady;
  for (andromeda::AnimatedValue* value : {&slow, &steady}) {
    value->settleSpring(1000.0, spring);
    CHECK(value->tick(1000));
  }
  // Five 100 ms frames reach where 500 ms of 10 ms frames do: a slow frame drops frames, not time.
  for (int i = 1; i <= 50; ++i) {
    steady.tick(1000.0 + 10.0 * i);
    if (i % 10 == 0) {
      slow.tick(1000.0 + 10.0 * i);
    }
  }
  CHECK(std::abs(slow.current() - steady.current()) < 1e-9);
  andromeda::AnimatedValue::setStallClamp(false);
}

ANDROMEDA_TEST(animatedValueFirstFrameMovesWithKnownRefresh) {
  // On a fixed-refresh output the first frame of a motion from rest shows one period of it, not the resting value.
  andromeda::AnimatedValue::setFirstStep(10.0);
  andromeda::AnimatedValue value;
  value.retarget(100.0, 100, andromeda::Easing::Linear);
  CHECK(value.tick(1000.0));
  andromeda::AnimatedValue::setFirstStep(0.0);
  CHECK(std::abs(value.current() - 10.0) < 1e-9);
}

ANDROMEDA_TEST(animatedColorFirstFrameMovesWithKnownRefresh) {
  andromeda::AnimatedValue::setFirstStep(10.0);
  andromeda::AnimatedColor color(0.0F, 0.0F, 0.0F, 0.0F);
  color.retarget({0.0F, 0.0F, 0.0F, 1.0F}, 100, andromeda::Easing::Linear);
  CHECK(color.tick(1000.0));
  andromeda::AnimatedValue::setFirstStep(0.0);
  CHECK(std::abs(color.a() - 0.1F) < 1e-6F);
}

ANDROMEDA_TEST(animatedValueKeepsSubMillisecondTime) {
  // Frames tick at vblank instants that fall between milliseconds; the timeline must not round them away.
  andromeda::AnimatedValue value;
  value.retarget(100.0, 10, andromeda::Easing::Linear);
  CHECK(value.tick(1000.0));
  CHECK(value.tick(1000.5));
  CHECK(std::abs(value.current() - 5.0) < 1e-9);
  CHECK(value.tick(1006.06));
  CHECK(std::abs(value.current() - 60.6) < 1e-6);
}

ANDROMEDA_TEST(interruptedSpringRetargetKeepsItsSpeed) {
  const andromeda::AnimationCurve spring{
      .easing = andromeda::Easing::Spring, .spring = {.damping = 1.0, .stiffness = 900.0, .mass = 1.0}
  };
  andromeda::AnimatedValue value;
  value.retarget(1000.0, 0, spring);
  CHECK(value.tick(1000));
  CHECK(value.tick(1050));
  const double position = value.current();
  const double speed = value.velocity();
  CHECK(speed > 1000.0);

  // A new target mid-flight bends the motion: same position, same speed, no restart from rest.
  value.retarget(2000.0, 0, spring);
  CHECK(value.tick(1050));
  CHECK_EQ(value.current(), position);
  CHECK(value.tick(1051));
  const double carried = (value.current() - position) / 0.001;
  CHECK(std::abs(carried - speed) < speed * 0.05);
  CHECK(value.tick(5000));
  CHECK_EQ(value.current(), 2000.0);
  CHECK(!value.animating());

  // A curve that cannot take a speed still starts the new target from rest.
  value.retarget(0.0, 200, andromeda::Easing::EaseOutCubic);
  value.tick(6000);
  CHECK(value.tick(6100));
  value.retarget(500.0, 200, andromeda::Easing::EaseOutCubic);
  CHECK_EQ(value.velocity(), 0.0);
}

ANDROMEDA_TEST(springCurveTimescaleComesFromItsParameters) {
  const auto stiff = andromeda::CurveRegistry::parse("spring:1,4000");
  const auto soft = andromeda::CurveRegistry::parse("spring:1,250");
  CHECK(stiff.has_value());
  CHECK(soft.has_value());
  if (!stiff || !soft) {
    return;
  }

  andromeda::AnimatedValue fast;
  fast.retarget(1.0, 5000, *stiff);
  andromeda::AnimatedValue slow;
  slow.retarget(1.0, 5000, *soft);

  // duration_ms never reaches a spring; the sixteenfold stiffness quarters the settle time.
  CHECK(fast.durationMs() != 5000);
  CHECK(slow.durationMs() != 5000);
  const double stiffnessRatio = static_cast<double>(slow.durationMs()) / static_cast<double>(fast.durationMs());
  CHECK(std::abs(stiffnessRatio - 4.0) < 0.05);

  // Mass is the other half of the timescale: four times the mass takes twice as long.
  const int light = andromeda::springDurationMs({.damping = 1.0, .stiffness = 1000.0, .mass = 1.0});
  const int heavy = andromeda::springDurationMs({.damping = 1.0, .stiffness = 1000.0, .mass = 4.0});
  const double massRatio = static_cast<double>(heavy) / static_cast<double>(light);
  CHECK(std::abs(massRatio - 2.0) < 0.05);

  // Damping shapes the response instead: it must not leave the timescale untouched either.
  CHECK(andromeda::springDurationMs({.damping = 2.0, .stiffness = 1000.0, .mass = 1.0}) > light);
}

ANDROMEDA_TEST(springCurveSettlesOnItsTargetBeforeTheTimelineEnds) {
  struct Case {
    const char* text;
    bool overshoots;
  };
  // Underdamped, critically damped, and overdamped all have to be within a tenth of a percent of the target on the
  // last frame, otherwise the timeline's final snap is a visible jump.
  for (const Case& probe : {Case{"spring:0.4,600", true}, Case{"spring:1,600", false}, Case{"spring:2,600", false}}) {
    const auto curve = andromeda::CurveRegistry::parse(probe.text);
    CHECK(curve.has_value());
    if (!curve) {
      continue;
    }
    CHECK(std::abs(andromeda::applyEasing(*curve, 0.999) - 1.0) < 0.001);

    double peak = 0.0;
    for (int sample = 0; sample <= 1000; ++sample) {
      peak = std::max(peak, andromeda::applyEasing(*curve, static_cast<double>(sample) / 1000.0));
    }
    CHECK_EQ(peak > 1.001, probe.overshoots);
  }
}

ANDROMEDA_TEST(overdampedSpringVelocityMatchesItsPositionDerivative) {
  constexpr double sampleTime = 0.075;
  constexpr double delta = 0.000001;
  const andromeda::SpringConfig spring{.damping = 2.0, .stiffness = 100.0, .mass = 1.0};

  double velocity = 0.0;
  static_cast<void>(andromeda::solveSpringPhysics(0.0, 1.0, 2.0, sampleTime, spring, &velocity));
  const double before = andromeda::solveSpringPhysics(0.0, 1.0, 2.0, sampleTime - delta, spring);
  const double after = andromeda::solveSpringPhysics(0.0, 1.0, 2.0, sampleTime + delta, spring);
  const double derivative = (after - before) / (2.0 * delta);

  CHECK(std::abs(velocity - derivative) < 0.00001);
}

ANDROMEDA_TEST(springDisplacementBoundIncludesPositionAndVelocityEnergy) {
  const andromeda::SpringConfig spring{.damping = 1.0, .stiffness = 100.0, .mass = 1.0};

  CHECK(std::abs(andromeda::springDisplacementBound(1.25, 1.0, 0.0, spring) - 0.25) < 1e-12);
  CHECK(std::abs(andromeda::springDisplacementBound(1.0, 1.0, 2.0, spring) - 0.2) < 1e-12);
  CHECK(std::abs(andromeda::springDisplacementBound(1.15, 1.0, 2.0, spring) - std::hypot(0.15, 0.2)) < 1e-12);
}

ANDROMEDA_TEST(springTailFinishesOnlyInsideTheTargetPixelsRoundingCell) {
  const andromeda::SpringConfig spring{.damping = 1.0, .stiffness = 100.0, .mass = 1.0};

  andromeda::AnimatedValue halfPixel{0.5};
  halfPixel.settleSpring(0.0, spring, 0.0);
  CHECK(halfPixel.tick(1000));
  CHECK(!halfPixel.finishSpringTail(1.0));
  CHECK(halfPixel.animating());

  andromeda::AnimatedValue insidePixel{0.49};
  insidePixel.settleSpring(0.0, spring, 0.0);
  CHECK(insidePixel.tick(1000));
  CHECK(insidePixel.finishSpringTail(1.0));
  CHECK(!insidePixel.animating());
  CHECK_EQ(insidePixel.current(), 0.0);

  andromeda::AnimatedValue offCenter{0.8};
  offCenter.settleSpring(0.49, spring, 0.0);
  CHECK(offCenter.tick(1000));
  CHECK(!offCenter.finishSpringTail(1.0));
  CHECK(offCenter.animating());

  andromeda::AnimatedValue release{0.3};
  release.settleSpring(0.3, spring, 4.0);
  CHECK(release.tick(1000));
  CHECK(!release.finishSpringTail(587.0));
  CHECK(release.animating());

  andromeda::AnimatedValue durationSpring{0.0};
  durationSpring.retarget(0.1, 100, andromeda::Easing::Spring);
  CHECK(durationSpring.tick(1000));
  CHECK(!durationSpring.finishSpringTail(1.0));
  CHECK(durationSpring.animating());

  const andromeda::SpringConfig overdamped{.damping = 2.0, .stiffness = 100.0, .mass = 1.0};
  andromeda::AnimatedValue overdampedRelease{0.0};
  overdampedRelease.settleSpring(0.0, overdamped, 30.0);
  CHECK(overdampedRelease.tick(1000));
  CHECK(overdampedRelease.tick(1012));
  CHECK(!overdampedRelease.finishSpringTail(1.0));
  CHECK(overdampedRelease.animating());
}

ANDROMEDA_TEST(springTailPresentationDeceleratesAtTheReportedRefreshRate) {
  constexpr double step = 587.0;
  const andromeda::SpringConfig spring{.damping = 1.0, .stiffness = 1000.0, .mass = 1.0};
  const auto checkDirection = [spring](double from, double target) {
    andromeda::AnimatedValue value{from};
    value.settleSpring(target, spring, 0.0);
    CHECK(value.tick(1000));

    int firstFrameAtThreePixels = -1;
    int firstFrameAtTwoPixels = -1;
    int firstFrameAtOnePixel = -1;
    int firstFrameAtTarget = -1;
    bool finishedTail = false;
    for (int frame = 1; frame < 200 && value.animating(); ++frame) {
      CHECK(value.tick(1000 + static_cast<uint64_t>(frame * 1000 / 165)));
      const int solvedOffset = static_cast<int>(std::lround((value.target() - value.current()) * step));
      finishedTail = value.finishSpringTail(step) || finishedTail;

      const int presentedOffset = static_cast<int>(std::lround((value.target() - value.current()) * step));
      CHECK_EQ(presentedOffset, solvedOffset);
      const int offset = std::abs(presentedOffset);
      if (offset == 3 && firstFrameAtThreePixels < 0) {
        firstFrameAtThreePixels = frame;
      } else if (offset == 2 && firstFrameAtTwoPixels < 0) {
        firstFrameAtTwoPixels = frame;
      } else if (offset == 1 && firstFrameAtOnePixel < 0) {
        firstFrameAtOnePixel = frame;
      } else if (offset == 0 && firstFrameAtTarget < 0) {
        firstFrameAtTarget = frame;
      }
    }

    CHECK(firstFrameAtThreePixels >= 0);
    CHECK(firstFrameAtTwoPixels > firstFrameAtThreePixels);
    CHECK(firstFrameAtOnePixel > firstFrameAtTwoPixels);
    CHECK(firstFrameAtTarget > firstFrameAtOnePixel);
    const int threeToTwoFrames = firstFrameAtTwoPixels - firstFrameAtThreePixels;
    const int twoToOneFrames = firstFrameAtOnePixel - firstFrameAtTwoPixels;
    const int oneToTargetFrames = firstFrameAtTarget - firstFrameAtOnePixel;
    CHECK(twoToOneFrames >= threeToTwoFrames);
    CHECK(oneToTargetFrames >= twoToOneFrames);
    CHECK(finishedTail);
    CHECK(!value.animating());
    CHECK_EQ(value.current(), target);
  };

  checkDirection(0.0, 4.0);
  checkDirection(4.0, 0.0);
}

ANDROMEDA_TEST(physicsSpringKeepsShaderIdentityWhenProgressReverses) {
  andromeda::AnimatedValue value;
  value.settleSpring(1.0, andromeda::SpringConfig{.damping = 0.1, .stiffness = 100.0, .mass = 1.0}, 0.0);
  const uint64_t transitionId = value.transitionId();
  const auto seed = value.shaderSeed();

  CHECK(value.tick(1000));
  CHECK(value.tick(1320));
  const double forwardProgress = value.progress();
  CHECK(value.tick(1640));
  CHECK(value.progress() < forwardProgress);
  CHECK_EQ(value.transitionId(), transitionId);
  CHECK(value.shaderSeed() == seed);
}

ANDROMEDA_TEST(animatedColorRefreshesCachedEndpointsWhenRetargeted) {
  const std::array<float, 4> red{1.0F, 0.0F, 0.0F, 0.2F};
  const std::array<float, 4> green{0.0F, 1.0F, 0.0F, 0.6F};
  const std::array<float, 4> blue{0.0F, 0.0F, 1.0F, 0.8F};
  andromeda::AnimatedColor color{red};

  color.retarget(green, 100, andromeda::Easing::Linear);
  CHECK(color.tick(1000));
  CHECK(color.tick(1050));
  const std::array<float, 4> firstMidpoint = color.current();

  color.retarget(blue, 100, andromeda::Easing::Linear);
  CHECK(color.tick(2000));
  CHECK(color.tick(2050));

  const andromeda::OkLab expectedLab =
      andromeda::interpolateOkLab(andromeda::srgbToOkLab(firstMidpoint), andromeda::srgbToOkLab(blue), 0.5F);
  const std::array<float, 4> expected = andromeda::okLabToSrgb(expectedLab, std::lerp(firstMidpoint[3], blue[3], 0.5F));
  checkColorNear(color.current(), expected);
}

ANDROMEDA_TEST(anInterruptedColorSpringKeepsItsSpeed) {
  const andromeda::AnimationCurve curve{
      .easing = andromeda::Easing::Spring, .spring = {.damping = 1.0, .stiffness = 1542.1}
  };
  andromeda::AnimatedColor color{0.0F, 0.0F, 0.0F, 0.2F};
  color.retarget({0.0F, 0.0F, 0.0F, 0.8F}, 0, curve);
  CHECK(color.tick(1000));
  CHECK(color.tick(1016));
  CHECK(color.tick(1032));
  const float rising = color.a();
  CHECK(rising > 0.2F && rising < 0.8F);

  // Sent back while it rises: it goes on up before it turns, and lands exactly.
  color.retarget({0.0F, 0.0F, 0.0F, 0.2F}, 0, curve);
  CHECK(color.tick(1040));
  CHECK(color.tick(1044));
  CHECK(color.a() > rising);
  CHECK(color.tick(1100));
  CHECK(color.a() < rising);
  CHECK(color.tick(3000));
  CHECK(!color.animating());
  CHECK_EQ(color.a(), 0.2F);
}

ANDROMEDA_TEST(aStallMovesAColorByOneLongFrame) {
  andromeda::AnimatedValue::setStallClamp(true);
  andromeda::AnimatedColor color{0.0F, 0.0F, 0.0F, 0.0F};
  color.retarget({0.0F, 0.0F, 0.0F, 1.0F}, 200, andromeda::Easing::Linear);
  CHECK(color.tick(1000));
  CHECK(color.tick(3000));
  CHECK(color.animating());
  CHECK(std::abs(color.a() - 0.25F) < 1e-5F);
  andromeda::AnimatedValue::setStallClamp(false);
}

ANDROMEDA_TEST(animatedColorRefreshesShaderIdentityOnlyWhenRetargeted) {
  andromeda::AnimatedColor color{1.0F, 0.0F, 0.0F};
  color.retarget(0.0F, 1.0F, 0.0F, 1.0F, 100, andromeda::AnimationCurve{});
  const uint64_t firstId = color.transitionId();
  const auto firstSeed = color.shaderSeed();
  CHECK(firstId != 0);
  checkShaderSeed(firstSeed);

  CHECK(color.tick(1000));
  CHECK(color.tick(1050));
  color.snap(color.current());
  CHECK_EQ(color.transitionId(), firstId);
  CHECK(color.shaderSeed() == firstSeed);

  color.retarget(color.current(), 100, andromeda::Easing::Linear);
  CHECK(color.transitionId() != firstId);
  CHECK(color.shaderSeed() != firstSeed);
  checkShaderSeed(color.shaderSeed());
}

ANDROMEDA_TEST(sharedSpringKeepsPositionAndVelocityWhenRetargeted) {
  desk::motion::Spring spring(0.0, 100.0, desk::motion::SpringConfig{.damping = 1.0, .stiffness = 900.0, .mass = 1.0});
  for (int i = 0; i < 3; ++i) {
    spring.step(1.0 / 60.0);
  }
  const double position = spring.value();
  const double velocity = spring.velocity();
  CHECK(velocity > 0.0);

  // Retargeting to the current position: a spring that keeps its velocity carries on past it before it returns.
  spring.retarget(position);
  CHECK_EQ(spring.value(), position);
  CHECK_EQ(spring.velocity(), velocity);
  CHECK(spring.step(1.0 / 60.0) > position);

  for (int i = 0; i < 600 && !spring.settled(); ++i) {
    spring.step(1.0 / 60.0);
  }
  CHECK(spring.settled());
  CHECK_EQ(spring.value(), position);
}

ANDROMEDA_TEST(aSpringSettlesWithinItsDuration) {
  const desk::motion::SpringConfig stiff{.damping = 1.0, .stiffness = 900.0, .mass = 1.0};
  desk::motion::Spring spring(0.0, 1.0, stiff);
  spring.step((desk::motion::springDurationMs(stiff) + 1) / 1000.0);
  CHECK(spring.settled());
}

int main() { return RUN_TESTS(); }
