#include "render/animation/animation_manager.h"

#include "core/log.h"
#include "render/animation/motion_service.h"
#include "render/animation/token_spring.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <utility>

namespace {
  constexpr float kReducedMotionDurationMs = 1.0F;
  // The first step of an animation advances at most one frame, so a surface mapped late still starts near the start value.
  constexpr float kFirstStepMs = 1000.0F / 60.0F;
  constexpr Logger kTraceLog("motion");

  const bool g_trace = [] {
    const char* env = std::getenv("DESK_MOTION_TRACE");
    return env != nullptr && env[0] != '\0' && env[0] != '0';
  }();
  thread_local std::string g_traceLabel;

  // The token name of a spring, or "custom". press and follow share values: "follow" is reported.
  const char* springName(const desk::motion::SpringConfig& spring) {
    const std::pair<const char*, const Tokens::Spring*> springs[] = {
        {"snap", &Tokens::springSnap},       {"trail", &Tokens::springTrail}, {"move", &Tokens::springMove},
        {"open", &Tokens::springOpen},       {"close", &Tokens::springClose}, {"morph", &Tokens::springMorph},
        {"collapse", &Tokens::springCollapse}, {"page", &Tokens::springPage}, {"follow", &Tokens::springFollow},
        {"release", &Tokens::springRelease}, {"fade", &Tokens::springFade},   {"fade_out", &Tokens::springFadeOut},
        {"adapt", &Tokens::springAdapt},
    };
    for (const auto& [name, token] : springs) {
      if (std::fabs(spring.stiffness - token->stiffness) < 0.05 && std::fabs(spring.damping - token->damping) < 0.005) {
        return name;
      }
    }
    return "custom";
  }
} // namespace

template <typename Pred> void AnimationManager::drop(Pred pred) {
  if (m_walking == 0) {
    std::erase_if(m_animations, pred);
    return;
  }
  // A setter's cancel (a destroyed node's) must not shift the list the tick walks; the walk's end erases it.
  for (auto& entry : m_animations) {
    if (pred(entry)) {
      entry.cancelled = true;
      entry.animation.finished = true;
    }
  }
}

MotionTraceLabel::MotionTraceLabel(std::string_view label) : m_previous(std::exchange(g_traceLabel, std::string(label))) {}

MotionTraceLabel::~MotionTraceLabel() { g_traceLabel = std::move(m_previous); }

void AnimationManager::traceMotion(
    Entry& entry, float from, float to, const desk::motion::SpringConfig& spring, bool restart
) {
  if (!g_trace) {
    return;
  }
  if (restart) {
    entry.traceLabel = g_traceLabel.empty() ? std::string("-") : g_traceLabel;
    entry.traceStart = std::chrono::steady_clock::now();
  }
  kTraceLog.info("motion {} {} {:.2f} {:.2f}", entry.traceLabel, springName(spring), from, to);
}

AnimationManager::AnimationManager() { MotionService::instance().registerManager(this); }

AnimationManager::~AnimationManager() { MotionService::instance().unregisterManager(this); }

AnimationManager::Id AnimationManager::animateTimer(
    float from, float to, float durationMs, Easing easing, std::function<void(float)> setter,
    std::function<void()> onComplete, const void* owner
) {
  return animateInternal(from, to, durationMs, easing, std::move(setter), std::move(onComplete), owner, false, false);
}

AnimationManager::Id AnimationManager::animateInternal(
    float from, float to, float durationMs, Easing easing, std::function<void(float)> setter,
    std::function<void()> onComplete, const void* owner, bool scaleDuration, bool respectMotionEnabled
) {
  const auto& motion = MotionService::instance();
  const bool reduceMotion = respectMotionEnabled && !motion.enabled();
  if (reduceMotion) {
    if (setter) {
      setter(to);
    }
    if (!onComplete) {
      return 0;
    }
  }

  float effectiveDurationMs = scaleDuration ? durationMs / motion.speed() : durationMs;
  if (reduceMotion) {
    effectiveDurationMs = kReducedMotionDurationMs;
  }

  if (effectiveDurationMs <= 0.0F) {
    if (setter) {
      setter(to);
    }
    if (onComplete) {
      onComplete();
    }
    return 0;
  }

  Id id = m_nextId++;
  m_animations.push_back(
      Entry{
          .id = id,
          .owner = owner,
          .respectMotionEnabled = respectMotionEnabled,
          .animation = Animation{
              .startValue = reduceMotion ? to : from,
              .endValue = to,
              .durationMs = effectiveDurationMs,
              .elapsedMs = reduceMotion ? kReducedMotionDurationMs : 0.0F,
              .easing = easing,
              .setter = std::move(setter),
              .onComplete = std::move(onComplete),
              .lastStep = m_lastTick,
          },
      }
  );
  return id;
}

AnimationManager::Id AnimationManager::animateSpring(
    float from, float to, const desk::motion::SpringConfig& spring, std::function<void(float)> setter,
    std::function<void()> onComplete, const void* owner, float velocity, Threshold unit
) {
  if (!MotionService::instance().enabled()) {
    return jump(to, unit, std::move(setter), std::move(onComplete), owner);
  }
  desk::motion::Spring motion(from, to, spring, velocity);
  motion.setThreshold(unit.value);
  Id id = m_nextId++;
  m_animations.push_back(
      Entry{
          .id = id,
          .owner = owner,
          .respectMotionEnabled = true,
          .animation = Animation{
              .startValue = from,
              .endValue = to,
              .setter = std::move(setter),
              .onComplete = std::move(onComplete),
              .spring = motion,
              .lastStep = m_lastTick,
              .threshold = unit.value,
              .clamp01 = unit.clamp01,
          },
      }
  );
  traceMotion(m_animations.back(), from, to, spring, true);
  return id;
}

AnimationManager::Id AnimationManager::jump(
    float to, Threshold unit, std::function<void(float)> setter, std::function<void()> onComplete, const void* owner,
    std::function<void()> onPass
) {
  if (setter) {
    setter(unit.clamp01 ? std::clamp(to, 0.0F, 1.0F) : to);
  }
  if (!onComplete && !onPass) {
    return 0;
  }
  const Id id = m_nextId++;
  m_animations.push_back(
      Entry{
          .id = id,
          .owner = owner,
          .respectMotionEnabled = true,
          .animation = Animation{
              .startValue = to,
              .endValue = to,
              .onComplete = std::move(onComplete),
              .spring = desk::motion::Spring(to, to, {}),
              .lastStep = m_lastTick,
              .gateFraction = onPass ? 0.0F : -1.0F,
              .onGate = std::move(onPass),
          },
      }
  );
  return id;
}

AnimationManager::Id AnimationManager::animateSpatial(
    float from, float to, const desk::motion::SpringConfig& spring, std::function<void(float)> setter,
    std::function<void()> onComplete, const void* owner, float velocity, Threshold unit
) {
  if (MotionService::instance().reduced()) {
    return jump(to, unit, std::move(setter), std::move(onComplete), owner);
  }
  return animateSpring(from, to, spring, std::move(setter), std::move(onComplete), owner, velocity, unit);
}

AnimationManager::Id AnimationManager::animateGlide(
    float from, float velocity, std::function<void(float)> setter, std::function<void()> onComplete, const void* owner,
    float step
) {
  constexpr auto kRestSpeed = static_cast<float>(desk::motion::kGlideRestSpeed);
  const auto& motion = MotionService::instance();
  if (!motion.enabled() || motion.reduced() || std::fabs(velocity) <= kRestSpeed) {
    return 0;
  }
  auto glide = desk::motion::glide(velocity, Tokens::motionProjectionDecay);
  if (step > 0.0F) {
    const double distance = std::round((from + glide.distance) / step) * step - from;
    if (distance * velocity <= 0.0) {
      return 0;
    }
    // The start speed is the finger's, so the slow-down is what bends to end on the step.
    glide = desk::motion::glide(velocity, std::exp(-velocity / distance / 1000.0));
  }
  const Id id = animateSpring(
      from, from + static_cast<float>(glide.distance), glide.spring, std::move(setter), std::move(onComplete), owner,
      velocity, Unit::Px
  );
  m_animations.back().animation.restSpeed = kRestSpeed;
  return id;
}

void AnimationManager::cancelRunning(Id id) {
  drop([id](const Entry& e) { return e.id == id && !e.animation.finished; });
}

AnimationManager::Id AnimationManager::drive(
    Id id, float from, float to, const desk::motion::SpringConfig& spring, std::function<void(float)> setter,
    std::function<void()> onComplete, const void* owner, float velocity, Threshold unit, bool spatial
) {
  const auto& motion = MotionService::instance();
  const bool instant = !motion.enabled() || (spatial && motion.reduced());
  if (!instant && id != 0) {
    for (auto& entry : m_animations) {
      if (entry.id == id && entry.animation.spring && !entry.animation.finished) {
        auto& anim = entry.animation;
        const float current = static_cast<float>(anim.spring->value());
        const float carried = velocity != 0.0F ? velocity : static_cast<float>(anim.spring->velocity());
        anim.spring = desk::motion::Spring(current, to, spring, carried);
        anim.spring->setThreshold(unit.value);
        anim.startValue = current;
        anim.endValue = to;
        anim.threshold = unit.value;
        anim.clamp01 = unit.clamp01;
        anim.gateFraction = -1.0F;
        anim.onGate = nullptr;
        anim.restSpeed = 0.0F;
        anim.setter = std::move(setter);
        anim.onComplete = std::move(onComplete);
        traceMotion(entry, current, to, spring, false);
        return id;
      }
    }
  }
  if (id != 0) {
    cancelRunning(id);
  }
  if (instant) {
    return jump(to, unit, std::move(setter), std::move(onComplete), owner);
  }
  return animateSpring(from, to, spring, std::move(setter), std::move(onComplete), owner, velocity, unit);
}

AnimationManager::Id AnimationManager::driveReveal(
    Id id, float from, bool in, const desk::motion::SpringConfig& travel, float travelPx,
    std::function<void(float)> setter, std::function<void()> onComplete, const void* owner
) {
  const bool fades = MotionService::instance().reduced();
  return drive(
      id, from, in ? 1.0F : 0.0F, fades ? Style::spring(in ? Tokens::springFade : Tokens::springFadeOut) : travel,
      std::move(setter), std::move(onComplete), owner, 0.0F, fades ? Unit::Opacity : Threshold::px(travelPx)
  );
}

AnimationManager::Id AnimationManager::animateGated(
    float from, float to, const desk::motion::SpringConfig& spring, std::function<void(float)> setter, float fraction,
    std::function<void()> onPass, std::function<void()> onComplete, const void* owner, float velocity, Threshold unit,
    bool spatial
) {
  if (const MotionService& motion = MotionService::instance(); !motion.enabled() || (spatial && motion.reduced())) {
    return jump(to, unit, std::move(setter), std::move(onComplete), owner, std::move(onPass));
  }
  const Id id = animateSpring(from, to, spring, std::move(setter), std::move(onComplete), owner, velocity, unit);
  auto& anim = m_animations.back().animation;
  anim.gateFraction = std::clamp(fraction, 0.0F, 1.0F);
  anim.onGate = std::move(onPass);
  return id;
}

float AnimationManager::staggerDelayMs(int index) {
  return static_cast<float>(Tokens::motionStaggerMs) * static_cast<float>(std::clamp(index, 0, Tokens::motionStaggerMax - 1));
}

AnimationManager::Id AnimationManager::animateStaggered(
    int index, float from, float to, const desk::motion::SpringConfig& spring, std::function<void(float)> setter,
    std::function<void()> onComplete, const void* owner, Threshold unit
) {
  const auto& motion = MotionService::instance();
  const Id id = animateSpring(from, to, spring, std::move(setter), std::move(onComplete), owner, 0.0F, unit);
  if (id != 0 && motion.enabled() && !motion.reduced()) {
    m_animations.back().animation.delayMs = staggerDelayMs(index) / motion.speed();
  }
  return id;
}

float AnimationManager::velocity(Id id) const {
  for (const auto& entry : m_animations) {
    if (entry.id == id && entry.animation.spring && !entry.animation.finished) {
      return static_cast<float>(entry.animation.spring->velocity());
    }
  }
  return 0.0F;
}

bool AnimationManager::retarget(Id id, float to) {
  for (auto& entry : m_animations) {
    if (entry.id == id && entry.animation.spring && !entry.animation.finished) {
      entry.animation.endValue = to;
      if (MotionService::instance().enabled()) {
        if (g_trace) {
          kTraceLog.info("motion {} retarget {:.2f} {:.2f}", entry.traceLabel, entry.animation.spring->value(), to);
        }
        entry.animation.spring->retarget(to);
      } else {
        entry.animation.spring = desk::motion::Spring(to, to, {});
      }
      return true;
    }
  }
  return false;
}

bool AnimationManager::retarget(Id id, float to, const desk::motion::SpringConfig& spring) {
  for (auto& entry : m_animations) {
    if (entry.id == id && entry.animation.spring && !entry.animation.finished) {
      entry.animation.endValue = to;
      if (MotionService::instance().enabled()) {
        entry.animation.spring = desk::motion::Spring(
            entry.animation.spring->value(), to, spring, entry.animation.spring->velocity()
        );
        entry.animation.spring->setThreshold(entry.animation.threshold);
        traceMotion(entry, static_cast<float>(entry.animation.spring->value()), to, spring, false);
      } else {
        entry.animation.spring = desk::motion::Spring(to, to, {});
      }
      return true;
    }
  }
  return false;
}

void AnimationManager::cancel(Id id) {
  for (auto* list : m_dispatchLists) {
    for (auto& cb : *list) {
      cb.cancelled = cb.cancelled || cb.id == id;
    }
  }
  drop([id](const Entry& e) { return e.id == id; });
}

void AnimationManager::cancelAll() {
  for (auto* list : m_dispatchLists) {
    for (auto& cb : *list) {
      cb.cancelled = true;
    }
  }
  drop([](const Entry&) { return true; });
}

void AnimationManager::reduceMotion() {
  // A setter may start or cancel animations: walked by index as in tickAt. What a setter starts has jumped already.
  ++m_walking;
  const std::size_t count = m_animations.size();
  for (std::size_t i = 0; i < count; ++i) {
    if (!m_animations[i].respectMotionEnabled || m_animations[i].animation.finished) {
      continue;
    }
    runSetter(i, m_animations[i].animation.endValue);

    auto& anim = m_animations[i].animation;
    if (m_animations[i].cancelled) {
      continue;
    }
    if (anim.spring) {
      anim.spring = desk::motion::Spring(anim.endValue, anim.endValue, {});
      anim.delayMs = 0.0F;
      continue;
    }
    anim.startValue = anim.endValue;
    anim.durationMs = kReducedMotionDurationMs;
    anim.elapsedMs = kReducedMotionDurationMs;
  }
  if (--m_walking == 0) {
    std::erase_if(m_animations, [](const Entry& e) { return e.cancelled; });
  }
}

void AnimationManager::cancelForOwner(const void* owner) {
  if (owner == nullptr) {
    return;
  }
  for (auto* list : m_dispatchLists) {
    for (auto& cb : *list) {
      cb.cancelled = cb.cancelled || cb.owner == owner;
    }
  }
  drop([owner](const Entry& e) { return e.owner == owner; });
}

void AnimationManager::tick(float /*deltaMs*/) { tickAt(std::chrono::steady_clock::now()); }

void AnimationManager::runSetter(std::size_t index, float value) {
  // Runs from a local: an animate() in the setter may reallocate the list under the stored callable.
  std::function<void(float)> setter = std::exchange(m_animations[index].animation.setter, nullptr);
  if (!setter) {
    return;
  }
  setter(value);
  if (auto& stored = m_animations[index].animation.setter; !stored) {
    stored = std::move(setter);
  }
}

void AnimationManager::tickAt(std::chrono::steady_clock::time_point now) {
  now = std::max(now, m_lastTick);
  m_lastTick = now;
  // Callbacks run after the walk. Setters run during it and may start or cancel animations, so the walk goes by
  // index, re-reads its entry after each setter, and a cancel there marks the callbacks already collected.
  std::vector<Pending> completedCallbacks;
  std::vector<Pending> gateCallbacks;
  m_dispatchLists.push_back(&gateCallbacks);
  m_dispatchLists.push_back(&completedCallbacks);
  ++m_walking;

  for (std::size_t i = 0; i < m_animations.size(); ++i) {
    if (m_animations[i].animation.finished) {
      continue;
    }
    auto* anim = &m_animations[i].animation;

    const float gapMs = std::max(std::chrono::duration<float, std::milli>(now - anim->lastStep).count(), 0.0F);
    float stepMs = !anim->stepped ? std::min(gapMs, kFirstStepMs) : static_cast<float>(desk::motion::frameStepMs(gapMs));
    anim->stepped = true;
    anim->lastStep = now;

    if (anim->spring) {
      if (anim->delayMs > 0.0F) {
        anim->delayMs -= stepMs;
        if (anim->delayMs > 0.0F) {
          continue;
        }
        stepMs = 0.0F;
        anim->delayMs = 0.0F;
      }
      const float value = static_cast<float>(anim->spring->step(stepMs * MotionService::instance().speed() / 1000.0F));
      anim->finished = anim->spring->settled()
          || (anim->restSpeed > 0.0F && std::fabs(anim->spring->velocity()) < anim->restSpeed);
      runSetter(i, anim->clamp01 ? std::clamp(value, 0.0F, 1.0F) : value);
      Entry& entry = m_animations[i];
      anim = &entry.animation;
      if (entry.cancelled) {
        continue;
      }
      if (anim->onGate) {
        const float travel = anim->endValue - anim->startValue;
        const float progress = std::fabs(travel) > 1e-6F ? (value - anim->startValue) / travel : 1.0F;
        if (anim->finished || progress >= anim->gateFraction) {
          gateCallbacks.push_back({entry.id, entry.owner, std::move(anim->onGate)});
          anim->onGate = nullptr;
        }
      }
      if (anim->finished && anim->onComplete) {
        completedCallbacks.push_back({entry.id, entry.owner, std::move(anim->onComplete)});
      }
      if (g_trace && anim->finished && !entry.traceLabel.empty()) {
        kTraceLog.info(
            "settle {} {:.0f}", entry.traceLabel,
            std::chrono::duration<float, std::milli>(now - entry.traceStart).count()
        );
      }
      continue;
    }

    anim->elapsedMs += stepMs;
    float t = anim->durationMs > 0.0F ? anim->elapsedMs / anim->durationMs : 1.0F;

    if (t >= 1.0F) {
      t = 1.0F;
      anim->finished = true;
    }

    const float easedT = applyEasing(anim->easing, t);
    runSetter(i, anim->startValue + (anim->endValue - anim->startValue) * easedT);
    Entry& entry = m_animations[i];
    anim = &entry.animation;
    if (!entry.cancelled && anim->finished && anim->onComplete) {
      completedCallbacks.push_back({entry.id, entry.owner, std::move(anim->onComplete)});
    }
  }

  --m_walking;
  std::erase(m_dispatchLists, &completedCallbacks);
  std::erase(m_dispatchLists, &gateCallbacks);
  if (m_walking == 0) {
    std::erase_if(m_animations, [](const Entry& e) { return e.animation.finished; });
  }

  // A cancel from a callback marks the matching callbacks still pending in this list (and in outer ticks).
  std::vector<Pending> pending = std::move(gateCallbacks);
  pending.insert(
      pending.end(), std::make_move_iterator(completedCallbacks.begin()),
      std::make_move_iterator(completedCallbacks.end())
  );
  m_dispatchLists.push_back(&pending);
  for (std::size_t i = 0; i < pending.size(); ++i) {
    if (!pending[i].cancelled) {
      pending[i].fn();
    }
  }
  std::erase(m_dispatchLists, &pending);
}

void AnimationManager::stepNew(std::chrono::steady_clock::time_point now) {
  const auto isNew = [](const Animation& anim) {
    return anim.spring.has_value() && !anim.stepped && !anim.finished && anim.delayMs <= 0.0F;
  };
  if (std::ranges::none_of(m_animations, [&](const Entry& entry) { return isNew(entry.animation); })) {
    return;
  }
  // A frame that ticked keeps its time, so the next tick still advances by one whole frame.
  if (now - m_lastTick > std::chrono::duration<float, std::milli>(kFirstStepMs)) {
    m_lastTick = now;
  }
  ++m_walking;
  for (std::size_t i = 0; i < m_animations.size(); ++i) {
    Animation& anim = m_animations[i].animation;
    if (!isNew(anim)) {
      continue;
    }
    anim.stepped = true;
    anim.lastStep = m_lastTick;
    const float value = static_cast<float>(anim.spring->step(kFirstStepMs * MotionService::instance().speed() / 1000.0F));
    runSetter(i, anim.clamp01 ? std::clamp(value, 0.0F, 1.0F) : value);
  }
  if (--m_walking == 0) {
    std::erase_if(m_animations, [](const Entry& entry) { return entry.animation.finished; });
  }
}

bool AnimationManager::hasActive() const { return !m_animations.empty(); }
