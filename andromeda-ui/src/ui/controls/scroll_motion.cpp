#include "ui/controls/scroll_motion.h"

#include "design_tokens.h"
#include "platform/input_events.h"
#include "render/animation/animation_manager.h"
#include "render/animation/motion_service.h"
#include "render/scene/node.h"
#include "ui/style.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace {

  // Rulebook 7.7, thresholds: a release faster than this opens in its direction.
  constexpr float kPageFlickVelocity = 300.0F; // px/s

} // namespace

ScrollMotion::ScrollMotion(Node& owner, ShownCallback shown) : m_owner(owner), m_shown(std::move(shown)) {}

void ScrollMotion::setPageStep(float step) { m_pageStep = std::max(step, 0.0F); }

std::size_t ScrollMotion::pageCount() const noexcept {
  return m_pageStep > 0.0F ? static_cast<std::size_t>(std::ceil(m_last / m_pageStep - 0.01F)) + 1 : 1;
}

void ScrollMotion::setRange(float first, float last) {
  m_first = first;
  m_last = std::max(first, last);
}

float ScrollMotion::clamp(float offset) const noexcept { return std::clamp(offset, m_first, m_last); }

float ScrollMotion::bandDimension() const noexcept {
  return std::max(1.0F, m_pageStep > 0.0F ? m_pageStep : m_viewport);
}

void ScrollMotion::rest() {
  m_animation = 0;
  m_base = 0.0F;
  m_state = State::Rest;
  m_target = m_offset;
}

void ScrollMotion::stop() {
  if (m_animation != 0 && m_owner.animationManager() != nullptr) {
    m_owner.animationManager()->cancel(m_animation);
  }
  rest();
}

void ScrollMotion::jump(float offset) {
  stop();
  show(clamp(offset));
}

void ScrollMotion::place(float offset) {
  stop();
  m_offset = offset;
  m_overscroll = 0.0F;
  m_target = offset;
}

void ScrollMotion::shift(float delta) {
  m_offset += delta;
  m_target += delta;
  m_finger += delta;
  m_gripOffset += delta;
  if (m_state != State::Rest) {
    m_base += delta;
  }
}

void ScrollMotion::show(float position) {
  const float offset = clamp(position);
  const float overscroll = position - offset;
  const bool moved = std::abs(offset - m_offset) >= 0.001F;
  if (!moved && std::abs(overscroll - m_overscroll) < 0.001F) {
    return;
  }
  m_overscroll = overscroll;
  if (moved) {
    m_offset = offset;
  }
  if (m_state != State::Step && m_state != State::Settle) {
    m_target = m_offset;
  }
  m_shown(moved);
}

void ScrollMotion::fingerDown() {
  stop();
  m_state = State::Finger;
  const double excess =
      desk::motion::rubberBandExcess(std::abs(m_overscroll), bandDimension(), Tokens::motionRubberBand);
  m_finger = m_offset + std::copysign(static_cast<float>(excess), m_overscroll);
  m_gripOffset = m_offset;
  m_fingerSpeed.clear();
  m_fingerSpeed.push(m_finger, InputClock::now);
}

void ScrollMotion::fingerMove(float delta) {
  if (m_state != State::Finger) {
    fingerDown();
  }
  m_finger += delta;
  m_fingerSpeed.push(m_finger - m_base, InputClock::now);
  const float end = clamp(m_finger);
  const double shown =
      desk::motion::rubberBand(std::abs(m_finger - end), bandDimension(), Tokens::motionRubberBand);
  show(end + std::copysign(static_cast<float>(shown), m_finger - end));
}

bool ScrollMotion::fingerUp() {
  if (m_state != State::Finger) {
    return false;
  }
  const float velocity =
      static_cast<float>(m_fingerSpeed.velocity(InputClock::now)) / MotionService::instance().speed();
  rest();
  if (m_pageStep > 0.0F) {
    settlePage(velocity);
  } else if (m_overscroll != 0.0F) {
    const double share = desk::motion::rubberBandSlope(
        std::abs(m_finger - m_offset), bandDimension(), Tokens::motionRubberBand
    );
    settle(m_offset, velocity * static_cast<float>(share));
  } else {
    glide(velocity);
  }
  return true;
}

void ScrollMotion::glide(float velocity) {
  AnimationManager* const animations = m_owner.animationManager();
  if (animations == nullptr) {
    return;
  }
  m_animation = animations->animateGlide(
      m_offset, velocity,
      [this, animations](float position) {
        show(position + m_base);
        if (m_state == State::Glide && m_overscroll != 0.0F) {
          const float remaining = animations->velocity(m_animation);
          stop();
          settle(m_offset, remaining);
        }
      },
      [this] { rest(); }, &m_owner
  );
  if (m_animation != 0) {
    m_state = State::Glide;
    m_owner.markPaintDirty();
  }
}

void ScrollMotion::settle(float target, float velocity, Threshold unit) {
  AnimationManager* const animations = m_owner.animationManager();
  if (animations == nullptr) {
    show(target);
    return;
  }
  // Rulebook 7.8: under reduced motion a release settles on `close` and carries no speed.
  const bool reduced = MotionService::instance().reduced();
  m_state = State::Settle;
  m_target = target;
  m_animation = animations->drive(
      m_animation, position() - m_base, target - m_base,
      Style::spring(reduced ? Tokens::springClose : Tokens::springPage), [this](float value) { show(value + m_base); },
      [this] { rest(); }, &m_owner, reduced ? 0.0F : velocity, unit
  );
  m_owner.markPaintDirty();
}

void ScrollMotion::step(float delta, float notches) {
  // Content past its end is on its way back.
  if (delta == 0.0F || m_overscroll != 0.0F) {
    return;
  }
  const float gain = notches != 0.0F ? m_wheelGain.next(notches, InputClock::now) : 1.0F;
  const float target = clamp((m_state == State::Step ? m_target : m_offset) + delta * gain);
  AnimationManager* const animations = m_owner.animationManager();
  if (animations == nullptr) {
    show(target);
    return;
  }
  m_state = State::Step;
  m_target = target;
  m_animation = animations->drive(
      m_animation, m_offset - m_base, target - m_base, Style::spring(Tokens::springMove),
      [this](float value) { show(clamp(value + m_base)); }, [this] { rest(); }, &m_owner, 0.0F, Unit::Px
  );
  m_owner.markPaintDirty();
}

void ScrollMotion::glideTo(float offset) {
  const float target = clamp(offset);
  const float distance = target - m_offset;
  if (m_overscroll != 0.0F) {
    jump(target);
    return;
  }
  if (std::abs(distance) > 2.0F * m_viewport) {
    jump(target - std::copysign(m_viewport, distance));
  }
  step(target - (m_state == State::Step ? m_target : m_offset), 0.0F);
}

void ScrollMotion::turnPage(long pages) {
  if (m_pageStep <= 0.0F) {
    return;
  }
  const long to = std::lround(m_target / m_pageStep) + pages;
  goToPage(static_cast<std::size_t>(std::max(0L, to)));
}

void ScrollMotion::goToPage(std::size_t page) {
  settle(std::min(static_cast<float>(std::min(page, pageCount() - 1)) * m_pageStep, m_last), 0.0F, Unit::Px);
}

// Rulebook 7.7: the page nearest to the projected end, at most one from where the finger took hold.
void ScrollMotion::settlePage(float velocity) {
  const auto last = static_cast<long>(pageCount()) - 1;
  const auto start = std::clamp(std::lround(m_gripOffset / m_pageStep), 0L, last);
  const auto travel =
      static_cast<float>(desk::motion::projectedDistance(velocity / 1000.0F, Tokens::motionProjectionDecayStepped));
  long page = std::lround((m_offset + travel) / m_pageStep);
  if (page == start && std::abs(velocity) > kPageFlickVelocity) {
    page += velocity > 0.0F ? 1 : -1;
  }
  page = std::clamp(page, std::max(0L, start - 1), std::min(last, start + 1));
  settle(std::min(static_cast<float>(page) * m_pageStep, m_last), velocity);
}

void ScrollMotion::fit() {
  const float offset = clamp(position());
  const bool rangeMoved = offset != m_offset;
  const bool past = m_state == State::Finger || m_state == State::Settle;
  const float shown = std::abs(m_overscroll);
  m_overscroll = past ? std::clamp(position() - offset, -shown, shown) : 0.0F;
  m_offset = offset;
  switch (m_state) {
  case State::Rest:
    m_target = offset;
    break;
  case State::Finger:
    if (rangeMoved) {
      fingerDown();
    }
    break;
  case State::Glide:
    if (rangeMoved) {
      stop();
    }
    break;
  case State::Settle:
  case State::Step:
    if (const float target = clamp(m_target); target != m_target) {
      m_target = target;
      (void)m_owner.animationManager()->retarget(m_animation, target - m_base);
    }
    break;
  }
}
