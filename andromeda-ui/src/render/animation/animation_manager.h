#pragma once

#include "render/animation/animation.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

// DESK_MOTION_TRACE=1 logs "motion <label> <spring> <from> <to>" when a spring starts or retargets and
// "settle <label> <ms>" when it settles. Springs started while a MotionTraceLabel lives carry its label; others log "-".
class MotionTraceLabel {
public:
  explicit MotionTraceLabel(std::string_view label);
  ~MotionTraceLabel();
  MotionTraceLabel(const MotionTraceLabel&) = delete;
  MotionTraceLabel& operator=(const MotionTraceLabel&) = delete;

private:
  std::string m_previous;
};

class AnimationManager {
public:
  using Id = std::uint32_t;

  AnimationManager();
  ~AnimationManager();

  AnimationManager(const AnimationManager&) = delete;
  AnimationManager& operator=(const AnimationManager&) = delete;
  AnimationManager(AnimationManager&&) = delete;
  AnimationManager& operator=(AnimationManager&&) = delete;

  // Frame-time driver (a stall counts as 50 ms): ignores global motion enable/speed. Use for timeouts, continuous loops and
  // fixed-duration effects that must stay independent of the global animation settings (e.g. the wallpaper crossfade).
  Id animateTimer(
      float from, float to, float durationMs, Easing easing, std::function<void(float)> setter,
      std::function<void()> onComplete = {}, const void* owner = nullptr
  );
  // Spring motion: the spring sets the timing. Global motion speed scales it. With motion off it jumps to `to`; with
  // reduced motion it jumps when `unit` moves something (Px, Scale, Threshold::px) and runs when it only fades.
  Id animateSpring(
      float from, float to, const desk::motion::SpringConfig& spring, std::function<void(float)> setter,
      std::function<void()> onComplete = {}, const void* owner = nullptr, float velocity = 0.0F,
      Threshold unit = Unit::Opacity
  );
  // Progress gate: a spring that runs `onPass` once when it has covered `fraction` of its travel, so a choreography
  // follows the shape and not the clock. `onPass` may start a child spring.
  Id animateGated(
      float from, float to, const desk::motion::SpringConfig& spring, std::function<void(float)> setter,
      float fraction, std::function<void()> onPass, std::function<void()> onComplete = {},
      const void* owner = nullptr, float velocity = 0.0F, Threshold unit = Unit::Opacity, bool spatial = false
  );
  // Stagger for entries: child `index` starts 16 ms after child `index - 1`; children from the sixth on start together.
  // Exits never stagger. Without motion (off or reduced) every child starts at once.
  Id animateStaggered(
      int index, float from, float to, const desk::motion::SpringConfig& spring, std::function<void(float)> setter,
      std::function<void()> onComplete = {}, const void* owner = nullptr, Threshold unit = Unit::Opacity
  );
  [[nodiscard]] static float staggerDelayMs(int index);
  // Retarget, never restart: when `id` is a running spring, it moves to `to` and takes the new `setter`, `onComplete`,
  // `spring`, `unit` and gate base. It keeps its velocity unless `velocity` is non-zero. The replaced `onComplete`
  // is dropped and never called, so one `onComplete` must do the same job for every direction. Otherwise a new
  // spring starts at `from`. Returns the id (0 when it jumped and no completion is pending). `spatial` marks a
  // Unit::Progress that moves something; the other units say it themselves.
  Id drive(
      Id id, float from, float to, const desk::motion::SpringConfig& spring, std::function<void(float)> setter,
      std::function<void()> onComplete = {}, const void* owner = nullptr, float velocity = 0.0F,
      Threshold unit = Unit::Opacity, bool spatial = false
  );
  // drive() for something that comes (`in`) or goes: moves how much of it is there to 1 or 0, on the spring of its
  // travel of `travelPx`; with reduced motion on fade or fade_out. MotionService::reveal() turns a value into a look.
  Id driveReveal(
      Id id, float from, bool in, const desk::motion::SpringConfig& travel, float travelPx,
      std::function<void(float)> setter, std::function<void()> onComplete = {}, const void* owner = nullptr
  );
  // Units per second of a running spring; 0 when `id` is not one.
  [[nodiscard]] float velocity(Id id) const;
  // Spatial motion: a spring. With motion off or reduced it jumps to `to`; the caller crossfades on fade / fade_out.
  Id animateSpatial(
      float from, float to, const desk::motion::SpringConfig& spring, std::function<void(float)> setter,
      std::function<void()> onComplete = {}, const void* owner = nullptr, float velocity = 0.0F, Threshold unit = Unit::Scale
  );
  // Free scrolling after a release at `velocity` (rulebook 7.7): slows down from it and stops where the speed runs
  // out. With a `step` it runs out within 5 px of a multiple of it, never by turning back. 0 with motion off or
  // reduced, or for a speed too low to glide.
  Id animateGlide(
      float from, float velocity, std::function<void(float)> setter, std::function<void()> onComplete, const void* owner,
      float step = 0.0F
  );
  // Moves a running spring's target and keeps its velocity. False when `id` is not a running spring.
  bool retarget(Id id, float to);
  // Same, and switches to `spring` (for example expand -> collapse) without losing velocity.
  bool retarget(Id id, float to, const desk::motion::SpringConfig& spring);
  void cancel(Id id);
  void cancelAll();
  // Ends what the motion settings no longer allow: every spring with motion off, those that move with reduced motion.
  void reduceMotion();
  // Cancels any animations tagged with the given owner. Called from Node's destructor so that
  // animations holding a raw pointer to a scene node can never outlive their target.
  void cancelForOwner(const void* owner);
  // Steps to steady_clock::now(), for drivers without a frame clock.
  void tick(float deltaMs);
  // Steps every animation to frame time `now` by desk::motion::frameStepMs. A time earlier than the last
  // tick counts as the last tick, so surfaces that share this manager never step it twice or backwards.
  void tickAt(std::chrono::steady_clock::time_point now);
  // Moves springs no tick has reached by one frame, for a frame drawn at `now` that would show them at their start
  // value: the ones a surface started while it prepared that frame. Their completions and gates wait for the next tick.
  void stepNew(std::chrono::steady_clock::time_point now);
  [[nodiscard]] bool hasActive() const;

private:
  struct Entry {
    Id id = 0;
    const void* owner = nullptr;
    bool respectMotionEnabled = true;
    Animation animation;
    std::string traceLabel;
    std::chrono::steady_clock::time_point traceStart;
    bool cancelled = false;
  };

  struct Pending {
    Id id = 0;
    const void* owner = nullptr;
    std::function<void()> fn;
    bool cancelled = false;
  };

  std::vector<Entry> m_animations;
  // Callback lists being dispatched (nested tickAt calls stack); a cancel marks the matching pending entries.
  std::vector<std::vector<Pending>*> m_dispatchLists;
  Id m_nextId = 1;
  std::chrono::steady_clock::time_point m_lastTick;
  // Depth of the walks (tickAt, reduceMotion) over m_animations: while above 0 a cancel marks entries and the walk's end erases them.
  int m_walking = 0;

  template <typename Pred> void drop(Pred pred);
  void runSetter(std::size_t index, float value);

  // Motion off: runs the setter now and queues `onComplete` (and `onPass`) for the next tick as a settled entry.
  // The returned id is non-zero while that completion is pending, so a caller's `m_id = ...` never overwrites an id
  // the callback stored. 0 when there is no callback to run.
  Id jump(
      float to, Threshold unit, std::function<void(float)> setter, std::function<void()> onComplete,
      const void* owner, std::function<void()> onPass = {}
  );
  void cancelRunning(Id id);
  void traceMotion(Entry& entry, float from, float to, const desk::motion::SpringConfig& spring, bool restart);
  Id animateInternal(
      float from, float to, float durationMs, Easing easing, std::function<void(float)> setter,
      std::function<void()> onComplete, const void* owner, bool scaleDuration, bool respectMotionEnabled
  );
};
