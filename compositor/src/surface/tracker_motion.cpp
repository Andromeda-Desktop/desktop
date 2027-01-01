#include "surface/tracker_motion.h"

#include "core/animation.h"
#include "design_tokens.h"
#include "settings/animation_settings.h"
#include "surface/gesture_physics.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace andromeda {

  namespace {
    desk::motion::SpringConfig releaseSpring() {
      return motionSpring(Tokens::springSnap);
    }
  } // namespace

  void TrackerMotion::setRange(double minimum, double maximum) {
    m_minimum = std::min(minimum, maximum);
    m_maximum = std::max(minimum, maximum);
  }

  void TrackerMotion::addSnap(double position) { m_snaps.push_back(position); }

  double TrackerMotion::rubberBand(double position) const {
    return GesturePhysics::rubberBand(position, m_minimum, m_maximum, kOverscrollPx);
  }

  double TrackerMotion::restTarget(double projected) const {
    const double clamped = std::clamp(projected, m_minimum, m_maximum);
    if (m_snaps.empty()) {
      return clamped;
    }
    return *std::ranges::min_element(m_snaps, {}, [&](double snap) { return std::abs(snap - clamped); });
  }

  void TrackerMotion::begin(uint32_t timeMs) {
    m_tracker.reset();
    m_origin = m_position;
    m_phase = Phase::Interacting;
    MotionStarts::note();
    m_events.push_back({.kind = Event::Kind::Interacting, .timeMs = timeMs, .position = m_position});
  }

  void TrackerMotion::update(double delta, uint32_t timeMs) {
    if (m_phase != Phase::Interacting) {
      return;
    }
    m_tracker.push(delta, timeMs);
    m_position = rubberBand(m_origin + m_tracker.pos());
  }

  void TrackerMotion::end(uint32_t timeMs) {
    if (m_phase != Phase::Interacting) {
      return;
    }
    // A zero sample at the release lets idle time before letting go bleed off the speed.
    m_tracker.push(0.0, timeMs);
    const double target = restTarget(m_origin + m_tracker.projectedEndPos());
    const double velocity = m_tracker.velocity()
        * GesturePhysics::rubberBandDerivative(m_origin + m_tracker.pos(), m_minimum, m_maximum, kOverscrollPx);
    m_lastTickMs.reset();
    m_releaseMs = timeMs;
    startInertia(target, velocity, releaseSpring(), timeMs);
  }

  void TrackerMotion::moveTo(double target, const desk::motion::SpringConfig& spring, uint32_t timeMs) {
    if (m_phase == Phase::Interacting) {
      return;
    }
    const bool moving = m_phase == Phase::Inertia;
    const double velocity = moving ? m_spring.velocity() : 0.0;
    if (!moving) {
      m_lastTickMs.reset();
      m_releaseMs.reset();
    }
    startInertia(std::clamp(target, m_minimum, m_maximum), velocity, spring, timeMs);
  }

  void TrackerMotion::jumpTo(double target, uint32_t timeMs) {
    if (m_phase == Phase::Interacting) {
      return;
    }
    m_position = std::clamp(target, m_minimum, m_maximum);
    m_phase = Phase::Idle;
    m_events.push_back({.kind = Event::Kind::Idle, .timeMs = timeMs, .position = m_position});
  }

  void TrackerMotion::startInertia(
      double target, double velocity, const desk::motion::SpringConfig& spring, uint32_t timeMs
  ) {
    m_spring = desk::motion::Spring(m_position, target, spring, velocity);
    m_spring.setThreshold(kSpringEndPx);
    m_phase = Phase::Inertia;
    MotionStarts::note();
    m_events.push_back({.kind = Event::Kind::Inertia, .timeMs = timeMs, .position = target});
  }

  bool TrackerMotion::tick(double nowMs) {
    if (m_phase != Phase::Inertia) {
      return false;
    }
    const auto eventMs = static_cast<uint32_t>(static_cast<uint64_t>(nowMs));
    double stepMs = AnimatedValue::firstStep();
    if (m_lastTickMs) {
      stepMs = AnimatedValue::clockStep(nowMs - *m_lastTickMs);
    } else if (m_releaseMs) {
      // Signed: the frame clock samples the last vblank, which can precede the release event.
      stepMs = AnimatedValue::clockStep(static_cast<double>(static_cast<int32_t>(eventMs - *m_releaseMs)));
    }
    m_lastTickMs = nowMs;
    m_releaseMs.reset();
    m_position = m_spring.step(stepMs / 1000.0);
    if (m_spring.settled()) {
      m_position = m_spring.target();
      m_phase = Phase::Idle;
      m_events.push_back({.kind = Event::Kind::Idle, .timeMs = eventMs, .position = m_position});
    }
    return true;
  }

  std::vector<TrackerMotion::Event> TrackerMotion::takeEvents() { return std::exchange(m_events, {}); }

} // namespace andromeda
