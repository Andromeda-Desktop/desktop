#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

// A made-up sound for the gallery's previews of the visualizers.
[[nodiscard]] inline std::vector<float> sampleSpectrum(int bands) {
  std::vector<float> values;
  values.reserve(static_cast<std::size_t>(bands));
  for (int i = 0; i < bands; ++i) {
    const float at = static_cast<float>(i) / static_cast<float>(bands);
    const float beat = 0.55F + 0.45F * std::sin(at * 41.0F) * std::cos(at * 17.0F);
    values.push_back(std::max(0.08F, (1.0F - 0.65F * at) * beat));
  }
  return values;
}
