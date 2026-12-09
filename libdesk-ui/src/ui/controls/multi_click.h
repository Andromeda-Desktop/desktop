#pragma once

#include <cmath>
#include <cstdint>

// The one multi-click counter for text selection: 1 places, 2 selects a word, 3 a line, the 4th starts over.
// A press repeats the last one within kIntervalMs (event time) and kDistance logical px on each axis.
class MultiClick {
public:
  static constexpr std::uint32_t kIntervalMs = 400;
  static constexpr float kDistance = 6.0F;

  [[nodiscard]] int press(std::uint32_t timeMs, float x, float y) {
    const bool repeat = m_count > 0 && timeMs - m_time <= kIntervalMs && std::abs(x - m_x) <= kDistance
                        && std::abs(y - m_y) <= kDistance;
    m_count = repeat ? m_count % 3 + 1 : 1;
    m_time = timeMs;
    m_x = x;
    m_y = y;
    return m_count;
  }

  void reset() { m_count = 0; }

private:
  std::uint32_t m_time = 0;
  float m_x = 0.0F;
  float m_y = 0.0F;
  int m_count = 0;
};
