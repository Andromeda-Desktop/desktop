#pragma once

#include <algorithm>

// How much one face of a morph is drawn, 0..1, as a function of the shape's travel t (rulebook 7.4: gates are progress,
// not time). begin() starts a travel from what is on screen, so a morph that turns around mid-way never jumps.
class MotionPresence {
public:
  explicit constexpr MotionPresence(float value = 0.0F) noexcept : m_from(value), m_now(value) {}

  constexpr void begin() noexcept { m_from = m_now; }

  // Fades in over 30 % of the travel once it has passed `gate`; a face already partly drawn waits less.
  constexpr void enter(float t, float gate) noexcept {
    const float start = gate * (1.0F - m_from);
    m_now = m_from + (1.0F - m_from) * std::clamp((t - start) / 0.3F, 0.0F, 1.0F);
  }

  // Fades out over the first part of the travel, a quarter unless `by` says otherwise.
  constexpr void leave(float t, float by = 0.25F) noexcept { m_now = m_from * (1.0F - std::clamp(t / by, 0.0F, 1.0F)); }

  [[nodiscard]] constexpr float value() const noexcept { return m_now; }

private:
  float m_from;
  float m_now;
};
