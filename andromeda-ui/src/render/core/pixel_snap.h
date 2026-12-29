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

// Puts what was rastered for the pixel grid on it, also in a surface that is drawn larger as a whole. What a motion
// carries or grows (Node::sliding) and what is turned is left where it is: held on whole pixels it would hop from one to
// the next and tremble.
inline void snapOriginToPixels(Mat3& transform, float renderScale, bool sliding) {
  if (sliding || !isAxisAligned(transform)) {
    return;
  }
  transform.m[6] = snapToBufferPixel(transform.m[6], renderScale);
  transform.m[7] = snapToBufferPixel(transform.m[7], renderScale);
}
