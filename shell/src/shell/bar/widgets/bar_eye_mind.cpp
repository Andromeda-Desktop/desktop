#include "shell/bar/widgets/bar_eye_mind.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace {

  using Step = BarEyeMind::Step;
  using Toward = BarEyeMind::Toward;

  // A look each way, a blink, and back to the smile.
  constexpr std::array<Step, 6> kLookAround{{
      {.atMs = 0.0, .face = BarEyeFace::Open},
      {.atMs = 450.0, .face = BarEyeFace::Open, .toward = Toward::Aim},
      {.atMs = 1250.0, .face = BarEyeFace::Open, .toward = Toward::Back},
      {.atMs = 2050.0, .face = BarEyeFace::Open},
      {.atMs = 2350.0, .face = BarEyeFace::Open, .blink = true},
      {.atMs = 2900.0, .face = BarEyeFace::Smile},
  }};
  // In a corner: two looks into the screen, the second one longer.
  constexpr std::array<Step, 6> kLookInward{{
      {.atMs = 0.0, .face = BarEyeFace::Open},
      {.atMs = 450.0, .face = BarEyeFace::Open, .toward = Toward::Aim},
      {.atMs = 1150.0, .face = BarEyeFace::Open},
      {.atMs = 1500.0, .face = BarEyeFace::Open, .toward = Toward::Aim},
      {.atMs = 2500.0, .face = BarEyeFace::Open, .blink = true},
      {.atMs = 3050.0, .face = BarEyeFace::Smile},
  }};
  // Late in the evening: it nods off, starts up and nods off again.
  constexpr std::array<Step, 8> kNod{{
      {.atMs = 0.0, .face = BarEyeFace::Open},
      {.atMs = 700.0, .face = BarEyeFace::Sleepy},
      {.atMs = 2000.0, .face = BarEyeFace::Heavy},
      {.atMs = 2900.0, .face = BarEyeFace::Asleep},
      {.atMs = 3900.0, .face = BarEyeFace::Sleepy},
      {.atMs = 4600.0, .face = BarEyeFace::Heavy},
      {.atMs = 5300.0, .face = BarEyeFace::Asleep},
      {.atMs = 7300.0, .face = BarEyeFace::Smile},
  }};
  constexpr std::array<Step, 4> kFallAsleep{{
      {.atMs = 0.0, .face = BarEyeFace::Open},
      {.atMs = 700.0, .face = BarEyeFace::Sleepy},
      {.atMs = 2000.0, .face = BarEyeFace::Heavy},
      {.atMs = 2900.0, .face = BarEyeFace::Asleep},
  }};
  constexpr std::array<Step, 5> kWakeUp{{
      {.atMs = 0.0, .face = BarEyeFace::Wide},
      {.atMs = 600.0, .face = BarEyeFace::Wide, .blink = true},
      {.atMs = 950.0, .face = BarEyeFace::Wide, .blink = true},
      {.atMs = 1300.0, .face = BarEyeFace::Open},
      {.atMs = 2000.0, .face = BarEyeFace::Smile},
  }};
  constexpr std::array<Step, 4> kNotice{{
      {.atMs = 0.0, .face = BarEyeFace::Open, .toward = Toward::Aim},
      {.atMs = 1200.0, .face = BarEyeFace::Open, .toward = Toward::Aim, .blink = true},
      {.atMs = 1900.0, .face = BarEyeFace::Open},
      {.atMs = 2400.0, .face = BarEyeFace::Smile},
  }};
  constexpr std::array<Step, 2> kPeekAgain{{
      {.atMs = 0.0, .face = BarEyeFace::Open},
      {.atMs = 450.0, .face = BarEyeFace::Smile},
  }};
  constexpr std::array<Step, 2> kHappy{{
      {.atMs = 0.0, .face = BarEyeFace::Happy},
      {.atMs = 2200.0, .face = BarEyeFace::Smile},
  }};

  // Minutes from one look around to the next: seldom enough to be a small surprise, and not on a beat.
  constexpr std::array<int, 4> kGapMinutes{6, 8, 5, 7};
  constexpr int kNightFrom = 23;
  constexpr int kNightUntil = 5;
  // It watches a pointer that rests on the bar this much longer.
  constexpr double kWatchMs = 4000.0;
  // Two minutes without a touch: resting() comes after the first second.
  constexpr double kSleepAfterMs = 119000.0;

} // namespace

void BarEyeMind::play(std::span<const Step> steps, Kind kind, float along, float inward, double now) {
  m_steps = steps;
  m_kind = kind;
  m_step = 0;
  m_since = now;
  m_aimAlong = along;
  m_aimInward = inward;
  take(m_steps.front());
}

void BarEyeMind::take(const Step& step) {
  m_pose.face = step.face;
  const float turn = step.toward == Toward::Ahead ? 0.0F : step.toward == Toward::Aim ? 1.0F : -1.0F;
  m_pose.along = m_aimAlong * turn;
  m_pose.inward = m_aimInward * std::max(0.0F, turn);
  if (step.blink) {
    ++m_pose.blinks;
  }
}

void BarEyeMind::stop() { m_steps = {}; }

void BarEyeMind::settle(double now) {
  if (m_watchUntil.has_value() && now >= *m_watchUntil) {
    m_watchUntil.reset();
  }
  const auto rest = [this](BarEyeFace face, float along = 0.0F) {
    m_pose.face = face;
    m_pose.along = along;
    m_pose.inward = 0.0F;
  };
  if (m_hovered) {
    rest(BarEyeFace::Open);
  } else if (!m_moves || m_still) {
    rest(BarEyeFace::Smile);
  } else if (m_prompt) {
    rest(BarEyeFace::Shut);
  } else if (m_watchUntil.has_value()) {
    rest(BarEyeFace::Open, m_watchAlong);
  } else {
    rest(m_asleep ? BarEyeFace::Asleep : BarEyeFace::Smile);
  }
}

void BarEyeMind::setStill(bool still, double now) {
  if (still == m_still) {
    return;
  }
  m_still = still;
  stop();
  m_watchUntil.reset();
  settle(now);
}

void BarEyeMind::hover(bool hovered, double now) {
  if (hovered == m_hovered) {
    return;
  }
  m_hovered = hovered;
  stop();
  if (hovered) {
    m_asleep = false;
  }
  settle(now);
}

void BarEyeMind::pointer(float along, double now) {
  if (!m_moves || m_still) {
    return;
  }
  m_watchUntil = now + kWatchMs;
  m_watchAlong = along;
  if (m_steps.empty() || m_kind == Kind::Act) {
    m_asleep = false;
    stop();
    settle(now);
  }
}

void BarEyeMind::pointerLeft(double now) {
  if (m_watchUntil.has_value()) {
    m_watchUntil.reset();
    if (m_steps.empty()) {
      settle(now);
    }
  }
}

void BarEyeMind::resting(bool resting, double now) {
  if (!m_moves) {
    return;
  }
  if (resting) {
    m_sleepAt = now + kSleepAfterMs;
    return;
  }
  m_sleepAt.reset();
  if (std::exchange(m_asleep, false) && free()) {
    play(kWakeUp, Kind::Event, 0.0F, 0.0F, now);
  }
}

void BarEyeMind::notice(float along, float inward, double now) {
  // One look for a handful that come together, and none away from something good.
  const bool busy = !m_steps.empty() && m_kind == Kind::Event;
  if (free() && !m_asleep && !busy) {
    play(kNotice, Kind::Event, along, inward, now);
  }
}

void BarEyeMind::prompt(bool open, double now) {
  if (open == m_prompt) {
    return;
  }
  const bool shut = m_pose.face == BarEyeFace::Shut;
  m_prompt = open;
  stop();
  if (open) {
    m_asleep = false;
  }
  if (!open && shut) {
    play(kPeekAgain, Kind::Act, 0.0F, 0.0F, now);
  } else {
    settle(now);
  }
}

void BarEyeMind::done(double now) {
  if (free() && !m_asleep) {
    play(kHappy, Kind::Event, 0.0F, 0.0F, now);
  }
}

void BarEyeMind::minute(int hour, double now) {
  if (!m_moves || m_still || m_asleep) {
    return;
  }
  ++m_minutes;
  if (m_minutes < kGapMinutes[m_gap] || !free() || !m_steps.empty() || m_watchUntil.has_value()) {
    return;
  }
  m_minutes = 0;
  m_gap = (m_gap + 1) % kGapMinutes.size();
  if (hour >= kNightFrom || hour < kNightUntil) {
    play(kNod, Kind::Act, 0.0F, 0.0F, now);
  } else if (m_place == BarEyePlace::Middle) {
    play(kLookAround, Kind::Act, -1.0F, 0.0F, now);
  } else {
    play(kLookInward, Kind::Act, m_place == BarEyePlace::Start ? 1.0F : -1.0F, 0.0F, now);
  }
}

void BarEyeMind::advance(double now) {
  if (m_sleepAt.has_value() && now >= *m_sleepAt) {
    m_sleepAt.reset();
    if (free()) {
      m_asleep = true;
      m_watchUntil.reset();
      play(kFallAsleep, Kind::Act, 0.0F, 0.0F, now);
    }
  }
  if (m_steps.empty()) {
    if (m_watchUntil.has_value() && now >= *m_watchUntil) {
      settle(now);
    }
    return;
  }
  while (m_step + 1 < m_steps.size() && now >= m_since + m_steps[m_step + 1].atMs) {
    take(m_steps[++m_step]);
  }
  if (m_step + 1 == m_steps.size()) {
    stop();
    settle(now);
  }
}

std::optional<double> BarEyeMind::wakeAt() const noexcept {
  std::optional<double> at = m_sleepAt;
  const auto sooner = [&at](double when) { at = at.has_value() ? std::min(*at, when) : when; };
  if (!m_steps.empty()) {
    sooner(m_since + m_steps[m_step + 1].atMs);
  } else if (m_watchUntil.has_value()) {
    sooner(*m_watchUntil);
  }
  return at;
}

float barEyeAim(float distance, float scale) noexcept {
  const float far = std::abs(distance) / std::max(0.1F, scale);
  const float turn = far < 24.0F ? 0.0F : far < 200.0F ? 0.4F : far < 520.0F ? 0.7F : 1.0F;
  return std::copysign(turn, distance);
}

BarEyePlace barEyePlace(float middle, float length) noexcept {
  constexpr float kCorner = 0.15F;
  return middle < length * kCorner         ? BarEyePlace::Start
      : middle > length * (1.0F - kCorner) ? BarEyePlace::End
                                           : BarEyePlace::Middle;
}
