#pragma once

#include "design_tokens.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

// How much farther a wheel scrolls the faster it turns: 1 for a notch on its own, more while notches follow each other.
// It measures notches per time, so a wheel that reports parts of a notch gains the same as one that reports whole ones.
class WheelGain {
public:
  // `notches`: how far this event turned the wheel, signed; `nowMs` may wrap.
  [[nodiscard]] float next(float notches, std::uint32_t nowMs) {
    const float turned = std::abs(notches);
    if (notches * m_recent < 0.0F) {
      m_recent = 0.0F;
    }
    const float before = std::abs(m_recent) * std::exp(-static_cast<float>(nowMs - m_atMs) / Tokens::motionWheelMemoryMs);
    m_recent = std::copysign(before + turned, notches);
    m_atMs = nowMs;
    const float past = before + turned * 0.5F - Tokens::motionWheelFreeNotches;
    return std::clamp(1.0F + past * Tokens::motionWheelGain, 1.0F, Tokens::motionWheelGainMax);
  }

private:
  float m_recent = 0.0F; // notches turned lately, signed, fading over motionWheelMemoryMs
  std::uint32_t m_atMs = 0;
};
