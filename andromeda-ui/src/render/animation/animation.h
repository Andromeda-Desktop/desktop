#pragma once

#include "motion/desk_motion.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>

using desk::motion::Easing;

[[nodiscard]] inline float applyEasing(Easing easing, float t) {
  return static_cast<float>(desk::motion::applyEasing({.easing = easing}, t));
}

// What a spring animates; sets its idle threshold (rulebook 7.1 rule 9).
enum class Unit : std::uint8_t {
  Opacity, // 1/256
  Scale,   // 0.002
  Px,      // 0.5
  Progress, // 1/256, and the value stays in [0, 1] (reveals, opacity driven by a bouncing spring)
};

struct Threshold {
  float value = 1.0F / 256.0F;
  bool clamp01 = false;
  // Something changes its place or size: with reduced motion the spring jumps (rulebook 7.8).
  bool moves = false;

  constexpr Threshold() = default;
  constexpr Threshold(Unit unit) { // NOLINT(google-explicit-constructor): a Unit is a Threshold
    switch (unit) {
    case Unit::Px:
      value = 0.5F;
      moves = true;
      break;
    case Unit::Scale:
      value = 0.002F;
      moves = true;
      break;
    case Unit::Progress: clamp01 = true; break;
    case Unit::Opacity: break;
    }
  }
  // A 0..1 progress that maps to `travelPx` pixels: 0.5 px of travel.
  [[nodiscard]] static constexpr Threshold px(float travelPx) {
    Threshold t;
    t.value = 0.5F / (travelPx > 0.5F ? travelPx : 0.5F);
    t.clamp01 = true;
    t.moves = true;
    return t;
  }
  // Pixels after a finger let go: the only travel that still runs with reduced motion (rulebook 7.8).
  [[nodiscard]] static constexpr Threshold release() {
    Threshold t = Unit::Px;
    t.moves = false;
    return t;
  }
};

struct Animation {
  float startValue = 0.0F;
  float endValue = 0.0F;
  float durationMs = 0.0F;
  float elapsedMs = 0.0F;
  Easing easing = Easing::EaseOutQuad;
  std::function<void(float)> setter;
  std::function<void()> onComplete;
  bool finished = false;
  // Set for spring animations: the spring owns the timing and durationMs/easing do not apply.
  std::optional<desk::motion::Spring> spring;
  // Frame time of the last step; a new animation starts at the manager's last frame time.
  std::chrono::steady_clock::time_point lastStep;
  // False until the first frame tick, which advances at most one frame.
  bool stepped = false;
  float threshold = 0.0F;
  bool clamp01 = false;
  bool moves = false;
  // Stagger: the spring holds until this much time has passed.
  float delayMs = 0.0F;
  // Progress gate: runs once when the travel passes this fraction (0..1); negative = no gate.
  float gateFraction = -1.0F;
  std::function<void()> onGate;
  // A glide ends where it is once its speed falls under this many units per second; 0 = the spring settles.
  float restSpeed = 0.0F;
};
