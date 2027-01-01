#include "core/animation_loop.h"

#include "core/log.h"

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <typeinfo>

namespace andromeda {

  namespace {
#ifdef ANDROMEDA_TEST_IPC
    constexpr Logger kLog("animation");
#endif

    uint64_t monotonicClockMsec() {
      timespec now{};
      clock_gettime(CLOCK_MONOTONIC, &now);
      return static_cast<uint64_t>(now.tv_sec) * 1000 + static_cast<uint64_t>(now.tv_nsec) / 1'000'000;
    }
  } // namespace

  void AnimationLoop::add(Animatable& owner) {
    // Insert after every owner in an earlier or equal phase, so the registry
    // stays in phase order and registration order is preserved within a phase.
    const auto phase = owner.animationPhase();
    const auto at = std::ranges::find_if(m_owners, [phase](const Animatable* entry) {
      return entry->animationPhase() > phase;
    });
    m_owners.insert(at, &owner);
    wake();
  }

  void AnimationLoop::remove(Animatable& owner) { std::erase(m_owners, &owner); }

  uint64_t AnimationLoop::uptimeMs() const {
    const auto diff = std::chrono::steady_clock::now() - m_started;
    return std::chrono::duration_cast<std::chrono::milliseconds>(diff).count();
  }

  bool AnimationLoop::begin(double nowMsec) {
    if (nowMsec <= m_lastTickMsec) {
      return false;
    }
    m_lastTickMsec = nowMsec;
    return true;
  }

  bool AnimationLoop::tick(double nowMsec, uint64_t sceneSerial) {
    if (sceneSerial == m_sceneSerial && resting()) {
#ifdef ANDROMEDA_TEST_IPC
      checkResting();
#endif
      return false;
    }
    m_woken = false;
    m_sceneSerial = sceneSerial;
    m_starts = MotionStarts::count();
    // Iterate a copy so a registration during the pass cannot invalidate the walk.
    m_pass.assign(m_owners.begin(), m_owners.end());
    bool running = false;
    m_ticking = true;
    for (Animatable* owner : m_pass) {
      running = owner->tickAnimations(nowMsec) || running;
    }
    m_ticking = false;
    // The pass after the last step sees every owner at rest.
    m_woken = m_woken || running || active();
    return running;
  }

  bool AnimationLoop::active() const {
    return std::ranges::any_of(m_owners, [](const Animatable* owner) { return owner->hasActiveAnimations(); });
  }

#ifdef ANDROMEDA_TEST_IPC
  void AnimationLoop::checkResting() const {
    for (const Animatable* owner : m_owners) {
      if (owner->hasActiveAnimations()) {
        kLog.error("{} moves, and its start was not reported", typeid(*owner).name());
        std::abort();
      }
    }
  }
#endif

  bool AnimationLoop::activeFor(const Output* output) const {
    if (output == nullptr || resting()) {
      return false;
    }
    return std::ranges::any_of(m_owners, [output](const Animatable* owner) {
      return owner->hasActiveAnimations() && owner->animatesOn(output);
    });
  }

  uint64_t AnimationLoop::clockMsec() const {
    return static_cast<uint64_t>(frameClockMsec(static_cast<double>(monotonicClockMsec())));
  }

  double AnimationLoop::frameClockMsec(double monotonicMsec) const {
#ifdef ANDROMEDA_TEST_IPC
    if (m_frozenMsec) {
      return static_cast<double>(*m_frozenMsec);
    }
    return monotonicMsec + static_cast<double>(m_offsetMsec);
#else
    return monotonicMsec;
#endif
  }

#ifdef ANDROMEDA_TEST_IPC
  void AnimationLoop::freeze() {
    if (!m_frozenMsec) {
      m_frozenMsec = clockMsec();
    }
    allowRepeat();
  }

  void AnimationLoop::advance(uint64_t ms) {
    if (m_frozenMsec) {
      *m_frozenMsec += ms;
    }
  }

  void AnimationLoop::resume() {
    if (m_frozenMsec) {
      m_offsetMsec = static_cast<int64_t>(*m_frozenMsec) - static_cast<int64_t>(monotonicClockMsec());
      m_frozenMsec.reset();
    }
  }
#endif

} // namespace andromeda
