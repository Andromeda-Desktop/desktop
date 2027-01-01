#pragma once
#include "core/animation.h"

#include <chrono>
#include <cstdint>
#include <optional>
#include <vector>

namespace andromeda {

  // The frame tick: advances every registered owner once per instant, in phase order, on the clock all motion runs on.
  class AnimationLoop {
  public:
    AnimationLoop() = default;
    AnimationLoop(const AnimationLoop&) = delete;
    AnimationLoop& operator=(const AnimationLoop&) = delete;

    // The registry stays in phase order, and in order of arrival within a phase. An owner added during a pass ticks
    // from the next one on.
    void add(Animatable& owner);
    // A running pass still ticks the owner it removes, so nothing may destroy an owner while ticking() is true.
    void remove(Animatable& owner);

    // False when `nowMsec` is not past the last pass: the caller must not tick then. Outputs tick at their own vblank
    // instants, which interleave; animation state is shared, so an earlier instant never moves it backwards.
    [[nodiscard]] bool begin(double nowMsec);
    // One pass over every owner; true while anything still runs. A pass in which nothing runs is left out while nothing
    // called wake() and `sceneSerial` (wlr_scene_hit_serial) stands since the last one: a frame that only shows new
    // client content.
    bool tick(double nowMsec, uint64_t sceneSerial);
    // Something an owner may follow changed: the next pass takes place.
    void wake() { m_woken = true; }
    [[nodiscard]] bool ticking() const { return m_ticking; }

    [[nodiscard]] bool active() const;
    // Whether `output` has to keep scheduling frames; false for null.
    [[nodiscard]] bool activeFor(const Output* output) const;

    // Whole milliseconds on the clock every animation ticks from, for timers and effect time. It follows the monotonic
    // clock unless a test build froze it.
    [[nodiscard]] uint64_t clockMsec() const;
    // The animation clock, in fractional milliseconds, at a CLOCK_MONOTONIC instant such as an output's latest vblank.
    // Frames tick from it, so motion steps keep sub-millisecond spacing.
    [[nodiscard]] double frameClockMsec(double monotonicMsec) const;

    // An output handles its frame. Nested callbacks can change focus/rules while rendering. Such changes
    // defer effect selection to the owning view's idle callback.
    void beginOutputFrame() { ++m_outputFrameDepth; }
    void endOutputFrame() { --m_outputFrameDepth; }
    [[nodiscard]] bool handlingOutputFrame() const { return m_outputFrameDepth != 0; }

    void markStarted() { m_started = std::chrono::steady_clock::now(); }
    // Since markStarted.
    [[nodiscard]] uint64_t uptimeMs() const;
#ifdef ANDROMEDA_TEST_IPC
    // Holds the clock at this instant, which may tick once more.
    void freeze();
    // Moves a frozen clock forward.
    void advance(uint64_t ms);
    // Lets the instant of the last pass tick once more.
    void allowRepeat() {
      m_lastTickMsec = 0;
      wake();
    }
    // Continues from the frozen time, so animation time never runs backwards.
    void resume();
    [[nodiscard]] bool frozen() const { return m_frozenMsec.has_value(); }
#endif

  private:
    // Nothing ran after the last pass, and nothing woke the loop or began to move since.
    [[nodiscard]] bool resting() const { return !m_woken && m_starts == MotionStarts::count(); }
#ifdef ANDROMEDA_TEST_IPC
    // Aborts when an owner moves although the loop rests: its motion began without MotionStarts::note() or wake().
    void checkResting() const;
#endif

    std::vector<Animatable*> m_owners;
    std::vector<Animatable*> m_pass; // a member so a frame allocates nothing
    bool m_ticking = false;
    bool m_woken = true;
    uint64_t m_sceneSerial = 0; // at the start of the last pass
    uint64_t m_starts = 0;      // likewise
    double m_lastTickMsec = 0;
    unsigned m_outputFrameDepth = 0;
    std::chrono::steady_clock::time_point m_started;
#ifdef ANDROMEDA_TEST_IPC
    std::optional<uint64_t> m_frozenMsec;
    int64_t m_offsetMsec = 0;
#endif
  };

} // namespace andromeda
