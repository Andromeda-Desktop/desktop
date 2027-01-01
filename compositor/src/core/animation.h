#pragma once
#include "core/color.h"
#include "motion/desk_motion.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace andromeda {

  class Output;

  // A fresh id for one animation transition, never 0 (reserved for "no transition") and never repeated
  // for the process lifetime. Shared by every transition source, including drag physics.
  [[nodiscard]] uint64_t nextAnimationTransitionId();

  struct AnimationTransition {
    uint64_t id;
    std::array<float, 4> seed;
  };
  // Identity and random seed for native transitions, including directly controlled gestures.
  [[nodiscard]] AnimationTransition beginAnimationTransition();

  using desk::motion::AnimationCurve;
  using desk::motion::applyEasing;
  using desk::motion::BezierCurve;
  using desk::motion::Easing;
  using desk::motion::evaluateCurve;
  using desk::motion::kSpringEndLevel;
  using desk::motion::kSpringEndPx;
  using desk::motion::MonotonicEasing;
  using desk::motion::solveCubicBezier;
  using desk::motion::solveSpringPhysics;
  using desk::motion::SpringConfig;
  using desk::motion::springDisplacementBound;
  using desk::motion::springDurationMs;

  // Registry for named animation curves (supporting custom named beziers and springs)
  class CurveRegistry {
  public:
    static void registerCurve(std::string_view name, const AnimationCurve& curve);
    static void registerBezier(std::string_view name, double x1, double y1, double x2, double y2);
    static void
    registerSpring(std::string_view name, double damping = 0.75, double stiffness = 100.0, double mass = 1.0);
    [[nodiscard]] static std::optional<AnimationCurve> lookup(std::string_view name);
    [[nodiscard]] static AnimationCurve
    get(std::string_view name, const AnimationCurve& fallback = AnimationCurve{.easing = Easing::EaseOutCubic});
    [[nodiscard]] static bool has(std::string_view name);
    static bool unregisterCurve(std::string_view name);
    static void resetToDefaults();
    [[nodiscard]] static std::optional<AnimationCurve> parse(std::string_view str);
  };

  // Counts every motion that begins, so a frame after which none did asks no owner whether it moves (AnimationLoop).
  class MotionStarts {
  public:
    static void note() { ++s_count; }
    [[nodiscard]] static uint64_t count() { return s_count; }

  private:
    static inline uint64_t s_count = 0;
  };

  // Owners tick in phase order, and the order is load-bearing. Finishing an overview animation calls Server::focusView,
  // which moves the focused view to the front of the view registry; views must therefore be done with their pass before
  // any overlay runs. Within a phase the order does not matter.
  enum class AnimationPhase : uint8_t {
    Views,
    Workspaces,
    Overlays,
  };

  // Anything the frame tick advances. Joining the AnimationLoop is the only thing an owner has to do; the
  // three traversals (advance, is-anything-running, is-anything-running-for-this-output) all derive from this.
  class Animatable {
  public:
    Animatable() = default;
    virtual ~Animatable() = default;
    Animatable(const Animatable&) = delete;
    Animatable& operator=(const Animatable&) = delete;

    [[nodiscard]] virtual AnimationPhase animationPhase() const = 0;
    // Advance to `nowMsec`; true while anything is still running.
    virtual bool tickAnimations(double nowMsec) = 0;
    [[nodiscard]] virtual bool hasActiveAnimations() const = 0;
    // Whether `output` has to keep scheduling frames for this owner. An owner spanning every output (the overview)
    // answers true for all of them; one with no output yet answers false for all.
    [[nodiscard]] virtual bool animatesOn(const Output* output) const = 0;
  };

  // Identifies one of the CloseSnapshots for as long as it fades; 0 is never assigned.
  using CloseSnapshotId = uint64_t;
  constexpr CloseSnapshotId kInvalidCloseSnapshot = 0;

  // A single animatable scalar owned by the animated object. The owner ticks it from its own tickAnimations and reads
  // current() to drive its scene state. Retargeting mid-flight restarts the curve from the current value, so there is
  // no cancel bookkeeping and no snapping when a target changes.
  class AnimatedValue {
  public:
    AnimatedValue() = default;
    explicit AnimatedValue(double initialValue)
        : m_from(initialValue), m_target(initialValue), m_current(initialValue) {}

    // current = target = value; stops animating.
    void snap(double value);

    // Retargeting: always animates, even when `to` equals current(), so completion is always
    // observable via a final tick. Restarts smoothly from current with the full duration. A spring curve replaces
    // `durationMs` with its own springDurationMs(), because its parameters already define the timescale.
    void retarget(double to, int durationMs, Easing easing = Easing::EaseOutCubic);
    void retarget(double to, int durationMs, const AnimationCurve& curve);
    void retarget(double to, int durationMs, std::string_view curveName);
    void retargetBezier(double to, int durationMs, double x1, double y1, double x2, double y2);
    void retargetSpring(double to, double damping = 0.75, double stiffness = 100.0);
    // Physics spring: continues from the current value with `initialVelocity` in units per second and settles when
    // the solver reaches the target. Retargeting runs the same solver, but from rest over a precomputed duration.
    void settleSpring(double to, const SpringConfig& spring, double initialVelocity = 0.0);
    // Physics spring toward `to` that keeps the current value and velocity (rulebook 7.1 rule 5). A running value
    // continues from its last tick, so the next frame moves by a whole frame of the new spring instead of holding.
    void steerSpring(double to, const SpringConfig& spring);
    // Starts the clock at `nowMsec` (the frame clock) instead of the next tick, so the next frame already moves.
    void startClockAt(double nowMsec) { m_startMsec = nowMsec; }
    // Stop a physics spring once its remaining energy cannot leave the projected target's pixel rounding cell. Returns
    // true only when the spring was finished. The solver remains untouched while any visible motion is still possible.
    [[nodiscard]] bool finishSpringTail(double pixelsPerUnit);
    // Shift from, current and target by the same amount, keeping any motion intact. For a coordinate space that is
    // renumbered under a running animation.
    void translate(double delta);

    // Advances the value. Returns true when the value was animating at entry (i.e. the owner must apply current()). The
    // call that reaches the target returns true and leaves animating() false, so owners detect completion as (tick(now)
    // && !animating()).
    bool tick(double nowMsec);

    [[nodiscard]] double current() const { return m_current; }
    [[nodiscard]] double target() const { return m_target; }
    [[nodiscard]] double from() const { return m_from; }
    [[nodiscard]] bool animating() const { return m_animating; }
    [[nodiscard]] const AnimationCurve& curve() const { return m_curve; }
    [[nodiscard]] double velocity() const { return m_velocity; }
    [[nodiscard]] double progress() const;
    [[nodiscard]] uint64_t durationMs() const { return m_durationMsec; }
    [[nodiscard]] uint64_t transitionId() const { return m_transitionId; }
    [[nodiscard]] const std::array<float, 4>& shaderSeed() const { return m_shaderSeed; }

    // Whether tick() advances a running value by desk::motion::frameStepMs (rulebook 7.9) instead of the whole gap.
    // The output frame clock turns it on; off by default and on the frozen test clock, whose steps must land whole.
    static void setStallClamp(bool clamp) { s_stallClamp = clamp; }
    // The refresh period of the output that ticks next, ms; 0 when unknown. A value that starts from rest starts one
    // period before its first tick, so the first frame drawn already moves instead of repeating the resting one.
    static void setFirstStep(double msec) { s_firstStepMsec = msec; }
    [[nodiscard]] static double firstStep() { return s_firstStepMsec; }
    // How far a gap of the frame clock advances a motion, ms: never backwards, and a stall as one long frame.
    [[nodiscard]] static double clockStep(double gapMsec) {
      return s_stallClamp ? desk::motion::frameStepMs(gapMsec) : (gapMsec > 0.0 ? gapMsec : 0.0);
    }

  private:
    static inline bool s_stallClamp = false;
    static inline double s_firstStepMsec = 0.0;
    double m_from = 0.0;
    double m_target = 0.0;
    double m_current = 0.0;
    double m_velocity = 0.0;
    double m_initialVelocity = 0.0;
    double m_progress = 1.0; // linear fraction as of the last tick(); 1.0 when never animating
    double m_startMsec = 0;  // 0 = clock starts on the first tick
    double m_tickMsec = 0;   // frame clock of the last tick of this run; 0 at rest
    uint64_t m_durationMsec = 1;
    uint64_t m_transitionId = 0;
    std::array<float, 4> m_shaderSeed{};
    AnimationCurve m_curve{.easing = Easing::EaseOutCubic};
    bool m_animating = false;
    // Set by settleSpring(): tick() runs the physics solver instead of the duration curve.
    bool m_physics = false;
  };

  // A color that moves through OkLab, each channel an AnimatedValue, so an interrupted spring keeps its speed towards the
  // new color.
  class AnimatedColor {
  public:
    AnimatedColor() : AnimatedColor(0.0F, 0.0F, 0.0F, 1.0F) {}
    explicit AnimatedColor(const std::array<float, 4>& initialColor) { snap(initialColor); }
    AnimatedColor(float r, float g, float b, float a = 1.0F) : AnimatedColor(std::array<float, 4>{r, g, b, a}) {}

    // Snap immediately to target color
    void snap(const std::array<float, 4>& color);
    void snap(float r, float g, float b, float a = 1.0F);

    // Retargeting
    void retarget(const std::array<float, 4>& to, int durationMs, Easing easing = Easing::EaseOutCubic);
    void retarget(const std::array<float, 4>& to, int durationMs, const AnimationCurve& curve);
    void retarget(const std::array<float, 4>& to, int durationMs, std::string_view curveName);
    void retarget(float r, float g, float b, float a, int durationMs, const AnimationCurve& curve = AnimationCurve{});
    void retargetBezier(const std::array<float, 4>& to, int durationMs, double x1, double y1, double x2, double y2);
    void retargetSpring(const std::array<float, 4>& to, double damping = 0.75, double stiffness = 100.0);

    // Advances the color animation
    bool tick(double nowMsec);

    [[nodiscard]] const std::array<float, 4>& current() const { return m_current; }
    void current(float out[4]) const;

    [[nodiscard]] const std::array<float, 4>& target() const { return m_target; }
    [[nodiscard]] const std::array<float, 4>& from() const { return m_from; }
    [[nodiscard]] bool animating() const;
    // The timeline of the channel with the most travel stands for the color's.
    [[nodiscard]] const AnimationCurve& curve() const { return lead().curve(); }
    [[nodiscard]] double progress() const { return lead().progress(); }
    // The share of the way covered, the curve applied.
    [[nodiscard]] double travelled() const;
    [[nodiscard]] uint64_t durationMs() const { return lead().durationMs(); }
    [[nodiscard]] uint64_t transitionId() const { return lead().transitionId(); }
    [[nodiscard]] const std::array<float, 4>& shaderSeed() const { return lead().shaderSeed(); }

    [[nodiscard]] float r() const { return m_current[0]; }
    [[nodiscard]] float g() const { return m_current[1]; }
    [[nodiscard]] float b() const { return m_current[2]; }
    [[nodiscard]] float a() const { return m_current[3]; }

  private:
    [[nodiscard]] const AnimatedValue& lead() const { return m_channels[m_lead]; }

    std::array<float, 4> m_from{};
    std::array<float, 4> m_target{};
    std::array<float, 4> m_current{};
    std::array<AnimatedValue, 4> m_channels; // OkLab lightness, a, b, then alpha
    std::size_t m_lead = 0;
  };

} // namespace andromeda
