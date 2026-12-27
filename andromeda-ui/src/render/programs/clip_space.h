#pragma once

#include <cstdint>

// Surface coordinates to clip space. A GPU rounds corners to 1/256 px. Rounded to that grid here, a corner lands on the
// same spot in a target of any size, so a layer cut to the damage gets the pixels of a full repaint.
class ClipSpace {
public:
  ClipSpace(float surfaceWidth, float surfaceHeight, float viewportWidth, float viewportHeight) noexcept
      : m_gridX(viewportWidth / surfaceWidth * kGrid), m_gridY(viewportHeight / surfaceHeight * kGrid),
        m_clipX(2.0F / (viewportWidth * kGrid)), m_clipY(2.0F / (viewportHeight * kGrid)) {}

  [[nodiscard]] float x(float surfaceX) const noexcept { return rounded(surfaceX * m_gridX) * m_clipX - 1.0F; }
  [[nodiscard]] float y(float surfaceY) const noexcept { return 1.0F - rounded(surfaceY * m_gridY) * m_clipY; }

private:
  static constexpr float kGrid = 256.0F;

  static float rounded(float v) noexcept {
    return static_cast<float>(static_cast<std::int64_t>(v + (v < 0.0F ? -0.5F : 0.5F)));
  }

  float m_gridX;
  float m_gridY;
  float m_clipX;
  float m_clipY;
};
