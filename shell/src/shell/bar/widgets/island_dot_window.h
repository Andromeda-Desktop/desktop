#pragma once

#include <algorithm>

// The workspace dots of an islands bar show at most seven at a time, so many workspaces never stretch their island. The
// strip of dots slides behind that window with the current one in its middle, and a small dot at an end says more follow.
// Lengths in px along the bar.
namespace island_dot_window {

  inline constexpr int kShown = 7;
  inline constexpr float kEndScale = 4.0F / 7.0F;

  struct Window {
    float length = 0.0F; // of the visible part
    float offset = 0.0F; // of the strip's part before it
  };

  // `total`: the whole strip. `centre`: the middle of the current workspace's capsule on it.
  [[nodiscard]] inline Window window(float total, float centre, float dot, float capsule, float gap) {
    const float most = static_cast<float>(kShown - 1) * (dot + gap) + capsule;
    if (total <= most + 0.5F) {
      return {.length = total, .offset = 0.0F};
    }
    return {.length = most, .offset = std::clamp(centre - most * 0.5F, 0.0F, total - most)};
  }

  // The scale of the dot whose middle is at `centre` on the strip.
  [[nodiscard]] inline float dotScale(const Window& window, float total, float centre, float dot, float gap) {
    const float pitch = dot + gap;
    const float before = std::clamp(window.offset / pitch, 0.0F, 1.0F);
    const float after = std::clamp((total - window.length - window.offset) / pitch, 0.0F, 1.0F);
    const float fromStart = std::clamp((centre - window.offset - dot * 0.5F) / pitch, 0.0F, 1.0F);
    const float fromEnd = std::clamp((window.offset + window.length - dot * 0.5F - centre) / pitch, 0.0F, 1.0F);
    return 1.0F - (1.0F - kEndScale) * std::max(before * (1.0F - fromStart), after * (1.0F - fromEnd));
  }

} // namespace island_dot_window
