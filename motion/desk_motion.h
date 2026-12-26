#pragma once
// libdesk-motion: the one curve and spring solver shared by the compositor, the shell toolkit and our apps.
// Pure C++, no dependencies.

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace desk::motion {

  enum class Easing : uint8_t {
    Linear,
    EaseInSine,
    EaseOutSine,
    EaseInOutSine,
    EaseInQuad,
    EaseOutQuad,
    EaseInOutQuad,
    EaseInCubic,
    EaseOutCubic,
    EaseInOutCubic,
    EaseInQuart,
    EaseOutQuart,
    EaseInOutQuart,
    EaseInQuint,
    EaseOutQuint,
    EaseInOutQuint,
    EaseInExpo,
    EaseOutExpo,
    EaseInOutExpo,
    EaseInCirc,
    EaseOutCirc,
    EaseInOutCirc,
    EaseInBack,
    EaseOutBack,
    EaseInOutBack,
    EaseInElastic,
    EaseOutElastic,
    EaseInOutElastic,
    EaseInBounce,
    EaseOutBounce,
    EaseInOutBounce,
    Snappy,
    CustomBezier,
    Spring
  };

  struct BezierCurve {
    double x1 = 0.05;
    double y1 = 0.9;
    double x2 = 0.1;
    double y2 = 1.05;
    bool operator==(const BezierCurve&) const = default;
  };

  struct SpringConfig {
    double damping = 0.75;
    double stiffness = 100.0;
    double mass = 1.0;
    bool operator==(const SpringConfig&) const = default;
  };

  struct AnimationCurve {
    Easing easing = Easing::EaseOutCubic;
    BezierCurve bezier{};
    SpringConfig spring{};
    bool operator==(const AnimationCurve&) const = default;
  };

  // Rulebook 7.7: content dragged `excess` past a limit shows this far past it, approaching `dimension` without
  // reaching it; `coefficient` is motion.rubber_band.
  [[nodiscard]] constexpr double rubberBand(double excess, double dimension, double coefficient) {
    return (1.0 - 1.0 / (excess * coefficient / dimension + 1.0)) * dimension;
  }
  // The slope of rubberBand at `excess`: the share of finger travel past the limit that still moves the content.
  [[nodiscard]] constexpr double rubberBandSlope(double excess, double dimension, double coefficient) {
    const double denominator = excess * coefficient / dimension + 1.0;
    return coefficient / (denominator * denominator);
  }
  // The inverse of rubberBand: the finger travel past the limit that shows as `shown`, so a new grip on content that
  // is past its limit starts where the content is.
  [[nodiscard]] constexpr double rubberBandExcess(double shown, double dimension, double coefficient) {
    const double share = shown / dimension < 0.99 ? shown / dimension : 0.99;
    return (1.0 / (1.0 - share) - 1.0) * dimension / coefficient;
  }
  // Rulebook 7.7: how far a release at `velocityPerMs` travels before it stops at deceleration `rate` per ms
  // (motion.projection_decay; motion.projection_decay_stepped for stepped pagers).
  [[nodiscard]] constexpr double projectedDistance(double velocityPerMs, double rate) {
    return velocityPerMs * rate / (1.0 - rate);
  }
  // Free scrolling after a release at `velocity` per second: started with that velocity toward `distance`, the spring
  // only slows down, by `rate` per ms. It ends where the speed falls under kGlideRestSpeed.
  struct Glide {
    double distance = 0.0;
    SpringConfig spring{};
  };
  inline constexpr double kGlideRestSpeed = 10.0;
  [[nodiscard]] Glide glide(double velocity, double rate);

  // Rulebook 7.7: the speed of a finger from its last 100 ms of positions (least squares).
  class VelocityTracker {
  public:
    void clear() { m_samples.clear(); }
    // Times are ms of one clock and may wrap.
    void push(double position, std::uint32_t timeMs);
    // Units per second for a release at `nowMs`; 0 for a finger that rested before it.
    [[nodiscard]] double velocity(std::uint32_t nowMs) const;

  private:
    struct Sample {
      double position = 0.0;
      std::uint32_t timeMs = 0;
    };
    std::vector<Sample> m_samples;
  };
  // Rulebook 7.9: how far one frame advances motion, ms: the real gap since the last frame, so a slow frame drops
  // frames and the motion still ends on time; a gap over kStallGapMs (a hidden, frozen or newly mapped surface) is a
  // stall and advances kStallStepMs.
  inline constexpr double kStallGapMs = 250.0;
  inline constexpr double kStallStepMs = 50.0;
  [[nodiscard]] constexpr double frameStepMs(double gapMs) {
    return gapMs > kStallGapMs ? kStallStepMs : (gapMs > 0.0 ? gapMs : 0.0);
  }

  // Standalone math and evaluation functions
  [[nodiscard]] double solveCubicBezier(double x1, double y1, double x2, double y2, double x);
  // Wall-clock length of a spring curve: the time a unit step from rest needs to settle within
  // kSpringSettleEpsilon of its target. Stiffness and mass set that timescale, damping only the shape, so a spring
  // curve owns its duration and the configured duration_ms does not apply to it. Clamped to the duration_ms range.
  [[nodiscard]] int springDurationMs(const SpringConfig& config);
  [[nodiscard]] double solveSpringPhysics(
      double from, double to, double velocity, double elapsedSec, const SpringConfig& config,
      double* outVelocity = nullptr
  );
  // Upper bound on the displacement a damped spring can reach from its current position and velocity. The bound is
  // expressed in the same units as current and target and follows from the spring's remaining mechanical energy.
  [[nodiscard]] double
  springDisplacementBound(double current, double target, double velocity, const SpringConfig& config);
  [[nodiscard]] double applyEasing(const AnimationCurve& curve, double progress);
  [[nodiscard]] inline double evaluateCurve(const AnimationCurve& curve, double progress) {
    return applyEasing(curve, progress);
  }

  // Logical layout geometry must remain between its endpoints and advance in one direction. Curves that reverse or
  // overshoot are projected onto cumulative travel, so their timing remains visible for the full configured duration
  // without letting tiled boxes cross a protected boundary. Already bounded monotonic curves are evaluated directly.
  class MonotonicEasing {
  public:
    MonotonicEasing();
    explicit MonotonicEasing(const AnimationCurve& curve);

    void reset(const AnimationCurve& curve);
    [[nodiscard]] double value(double linearProgress) const;

  private:
    static constexpr std::size_t kSampleCount = 512;

    AnimationCurve m_curve{.easing = Easing::Linear};
    std::array<double, kSampleCount + 1> m_progress{};
    bool m_direct = true;
  };

  // Rulebook 7.1 rule 9: where the springs of a shape that the compositor and a client move together end, a quarter
  // pixel at scale 2 and half an 8-bit level.
  inline constexpr double kSpringEndPx = 0.125;
  inline constexpr double kSpringEndLevel = 0.5 / 255.0;

  // A spring that keeps its velocity when its target changes mid-flight.
  class Spring {
  public:
    Spring() = default;
    // velocity: units per second at the start, for example a finger's speed at release.
    Spring(double from, double to, const SpringConfig& config, double velocity = 0.0);

    // Moves the target; the motion continues from the current position and velocity.
    void retarget(double to);
    // Advances by `seconds` and returns the new position.
    double step(double seconds);
    [[nodiscard]] double value() const { return m_value; }
    [[nodiscard]] double target() const { return m_to; }
    [[nodiscard]] double velocity() const { return m_velocity; }
    [[nodiscard]] bool settled() const { return m_settled; }
    // Settles on the exact target once |x - target| < threshold and |v| < 62.5 x threshold. 0 keeps exact settling.
    void setThreshold(double threshold) { m_threshold = threshold; }

  private:
    double m_threshold = 0.0;
    SpringConfig m_config{};
    double m_from = 0.0;
    double m_to = 0.0;
    double m_value = 0.0;
    double m_velocity = 0.0;
    double m_startVelocity = 0.0;
    double m_elapsed = 0.0;
    bool m_settled = true;
  };

} // namespace desk::motion
