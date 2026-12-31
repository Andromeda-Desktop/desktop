#include "shell/auth/lock_eye_mind.h"

#include "shell/auth/auth_layout.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace {

  constexpr double kFirstVisitMs = 1200.0;
  // Then it comes back twice, each time later, and stays away until somebody does something: a lock screen left alone
  // draws nothing.
  constexpr std::array<double, 2> kVisitGapsMs{18000.0, 45000.0};
  constexpr int kVisits = 1 + static_cast<int>(kVisitGapsMs.size());
  // A visit: up, a look each way, a blink, and down.
  struct Step {
    double atMs;
    EyeLook look;
  };
  constexpr std::array<Step, 4> kVisit{{
      {0.0, EyeLook::Ahead},
      {900.0, EyeLook::Right},
      {1500.0, EyeLook::Left},
      {2050.0, EyeLook::Ahead},
  }};
  constexpr double kVisitMs = 2600.0;
  // It watches a pointer that rests this much longer.
  constexpr double kFollowMs = 2500.0;
  // A pointer that keeps moving does not bring it straight back.
  constexpr double kShyMs = 4000.0;
  // It is seen coming up with open eyes before it shuts them.
  constexpr double kShutAfterMs = 240.0;
  constexpr double kSettleMs = 2200.0;
  constexpr double kRejectedMs = 2600.0;
  constexpr double kSmileMs = 90.0;

} // namespace

void LockEyeMind::setLimits(bool still, bool idle, double now) {
  if (still == m_still && idle == m_idle) {
    return;
  }
  m_still = still;
  m_idle = idle;
  if (!wanders()) {
    m_nextVisit.reset();
    if (m_mode == Mode::Visit || m_mode == Mode::Follow) {
      leave(now);
    }
  }
}

void LockEyeMind::arrive(double now) {
  if (m_mode == Mode::Gone || m_mode == Mode::Leaving) {
    m_mode = Mode::Away;
    m_pose.up = false;
    m_pose.smile = false;
  }
  m_leftAt.reset();
  m_visits = kVisits;
  if (m_mode == Mode::Away) {
    plan(now, kFirstVisitMs);
  }
}

void LockEyeMind::pointer(std::optional<EyePlace> beside, double now) {
  if (m_still || m_mode == Mode::Guard || m_mode == Mode::Leaving || m_mode == Mode::Gone) {
    return;
  }
  if (m_mode == Mode::Away) {
    if (!wanders() || (m_leftAt.has_value() && now - *m_leftAt < kShyMs)) {
      return;
    }
    raise(Mode::Follow, nextPlace(beside), now);
  }
  m_mode = Mode::Follow;
  m_pose.look = EyeLook::Pointer;
  m_until = now + kFollowMs;
  m_visits = kVisits - 1;
}

void LockEyeMind::typing(bool typing, double now) {
  if (typing == m_typing) {
    return;
  }
  m_typing = typing;
  if (m_mode == Mode::Leaving || m_mode == Mode::Gone) {
    return;
  }
  m_visits = kVisits - 1;
  if (typing) {
    raise(Mode::Guard, EyePlace::Field, now);
    m_pose.look = EyeLook::Field;
    m_until = now + (m_still ? 0.0 : kShutAfterMs);
    advance(now);
  } else if (m_mode == Mode::Guard) {
    m_mode = Mode::Settle;
    m_pose.shut = false;
    m_until = now + kSettleMs;
  }
}

void LockEyeMind::reject(double now) {
  if (m_mode == Mode::Leaving || m_mode == Mode::Gone) {
    return;
  }
  // A new password may already be on its way: it keeps its eyes shut for that one.
  if (m_mode != Mode::Guard) {
    raise(Mode::Settle, m_pose.up ? m_pose.place : EyePlace::Field, now);
    m_pose.look = EyeLook::Ahead;
    m_until = now + kRejectedMs;
  }
  if (!m_still) {
    ++m_pose.shakes;
  }
}

void LockEyeMind::accept(double now) {
  if (m_mode == Mode::Leaving || m_mode == Mode::Gone) {
    return;
  }
  m_nextVisit.reset();
  m_mode = Mode::Gone;
  if (m_pose.up) {
    m_mode = Mode::Leaving;
    m_pose.shut = false;
    m_pose.smile = true;
    m_until = now + kSmileMs;
  }
}

void LockEyeMind::hide() {
  m_pose.up = false;
  m_pose.shut = false;
  m_pose.smile = false;
  m_mode = Mode::Away;
  m_typing = false;
  m_visits = 0;
  m_nextVisit.reset();
}

void LockEyeMind::advance(double now) {
  switch (m_mode) {
  case Mode::Away:
    if (m_nextVisit.has_value() && now >= *m_nextVisit) {
      raise(Mode::Visit, nextPlace(std::nullopt), now);
      m_step = 0;
      m_pose.look = kVisit.front().look;
      m_until = m_since + kVisit[1].atMs;
      --m_visits;
    }
    return;
  case Mode::Visit:
    if (now < m_until) {
      return;
    }
    if (++m_step >= kVisit.size()) {
      leave(now);
      return;
    }
    m_pose.look = kVisit[m_step].look;
    if (m_step + 1 == kVisit.size()) {
      ++m_pose.blinks;
      m_until = m_since + kVisitMs;
    } else {
      m_until = m_since + kVisit[m_step + 1].atMs;
    }
    return;
  case Mode::Follow:
  case Mode::Settle:
    if (now >= m_until) {
      leave(now);
    }
    return;
  case Mode::Guard:
    m_pose.shut = m_pose.shut || now >= m_until;
    return;
  case Mode::Leaving:
    if (now >= m_until) {
      m_pose.up = false;
      m_mode = Mode::Gone;
    }
    return;
  case Mode::Gone:
    return;
  }
}

std::optional<double> LockEyeMind::wakeAt() const noexcept {
  switch (m_mode) {
  case Mode::Away:
    return m_nextVisit;
  case Mode::Visit:
  case Mode::Follow:
  case Mode::Settle:
  case Mode::Leaving:
    return m_until;
  case Mode::Guard:
    return m_pose.shut ? std::nullopt : std::optional(m_until);
  case Mode::Gone:
    return std::nullopt;
  }
  return std::nullopt;
}

void LockEyeMind::raise(Mode mode, EyePlace place, double now) {
  m_mode = mode;
  m_since = now;
  m_nextVisit.reset();
  m_pose.up = true;
  m_pose.place = place;
  m_pose.shut = false;
  m_pose.smile = false;
}

void LockEyeMind::leave(double now) {
  m_mode = Mode::Away;
  m_pose.up = false;
  m_leftAt = now;
  if (m_visits > 0) {
    plan(now, kVisitGapsMs[static_cast<std::size_t>(std::clamp(kVisits - 1 - m_visits, 0, kVisits - 2))]);
  }
}

void LockEyeMind::plan(double now, double delay) {
  if (wanders()) {
    m_nextVisit = now + delay;
  }
}

EyePlace LockEyeMind::nextPlace(std::optional<EyePlace> taken) {
  constexpr std::array<EyePlace, 3> kPlaces{EyePlace::BottomLeft, EyePlace::TopLeft, EyePlace::BottomRight};
  EyePlace place = kPlaces[static_cast<std::size_t>(m_places++) % kPlaces.size()];
  if (place == taken) {
    place = kPlaces[static_cast<std::size_t>(m_places++) % kPlaces.size()];
  }
  return place;
}

float lockEyeUnit(float outputH, float scale) noexcept {
  // The A's size on the logo (auth_layout.cpp), which fills 400 units of the artwork.
  return std::clamp(outputH * 0.134F, 64.0F * scale, 160.0F * scale) / 400.0F;
}

EyeSpot lockEyeSpot(
    EyePlace place, const AuthPlacement& on, float outputW, float scale, bool ownerMessage
) noexcept {
  const float unit = lockEyeUnit(on.outputH, scale);
  // The eye with its border and shadow, and what of it stands over the edge.
  const float half = 125.0F * unit;
  const float shown = 100.0F * unit;
  // The switch-user pill ends here at the left, the session button starts here at the right. The Picture layout's row
  // has the keyboard, the network and the battery beside it.
  const float left = 290.0F * scale + half;
  const float right = outputW - (on.columnRests ? 310.0F : 80.0F) * scale - half;
  const EyeSpot top{.top = true, .x = outputW * 0.2F};
  if (on.keyboardTop > 0.0F) {
    return top;
  }
  switch (place) {
  case EyePlace::TopLeft:
    return top;
  case EyePlace::BottomLeft:
    return {.x = std::max(outputW * 0.24F, left)};
  case EyePlace::BottomRight:
    return {.x = std::min(outputW * 0.76F, right)};
  case EyePlace::Field:
    break;
  }
  // Under the field stand the hint and the owner's message; a field low on the screen has the eye beside them.
  const float text = !on.sheet.empty() ? on.sheet.bottom()
                                       : on.capsule.bottom() + (28.0F + (ownerMessage ? 56.0F : 0.0F)) * scale;
  const float x = on.columnCx;
  return {.x = text + shown <= on.outputH ? x : x - 168.0F * scale - half};
}

EyeGaze lockEyeGaze(float dx, float dy, float unit) noexcept {
  const float distance = std::hypot(dx, dy);
  if (distance < 1.0F || unit <= 0.0F) {
    return {};
  }
  // Full at three eyes away.
  const float reach = std::min(1.0F, distance / (640.0F * unit)) / distance;
  return {.x = 16.0F * dx * reach, .y = 9.0F * dy * reach};
}
