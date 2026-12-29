#pragma once

#include "render/core/mat3.h"

#include <algorithm>
#include <cmath>

[[nodiscard]] inline bool isAxisAligned(const Mat3& transform) {
  constexpr float kEpsilon = 0.0001F;
  return std::abs(transform.m[1]) <= kEpsilon && std::abs(transform.m[3]) <= kEpsilon;
}

[[nodiscard]] inline float snapToBufferPixel(float value, float renderScale) {
  const float safeScale = std::max(1.0F, renderScale);
  return std::round(value * safeScale) / safeScale;
}

// Puts what was rastered for the pixel grid on it. Drawn larger or smaller it has no grid to keep to, and is left where
// it is: held on whole pixels, an icon that grows would hop from one to the next and tremble. So would a turned one.
inline void snapOriginToPixels(Mat3& transform, float renderScale) {
  constexpr float kEpsilon = 0.0001F;
  if (!isAxisAligned(transform)) {
    return;
  }
  if (std::abs(std::abs(transform.m[0]) - 1.0F) <= kEpsilon) {
    transform.m[6] = snapToBufferPixel(transform.m[6], renderScale);
  }
  if (std::abs(std::abs(transform.m[4]) - 1.0F) <= kEpsilon) {
    transform.m[7] = snapToBufferPixel(transform.m[7], renderScale);
  }
}
