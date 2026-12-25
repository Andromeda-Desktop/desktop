#pragma once

#include <algorithm>

// The workspace dots of an islands bar show at most seven at a time, so many workspaces never stretch their island. The
// strip of dots slides behind that window with the current one in its middle, and a small dot at an end says more follow.
// Lengths in px along the bar.
namespace island_dot_window {

  inline constexpr int kShown = 7;
  inline constexpr float kEndScale = 4.0F / 7.0F;
  // Beside the dock the strip has the length of four dots, whatever their number: the current workspace's capsule fills
  // what the others leave, so the apps after it never move (user, 2026-12-24).
  inline constexpr int kShownBesideDock = 4;

  // The strip that shows `shown` dots, one of them the current workspace's `capsule`.
  [[nodiscard]] inline float length(int shown, float dot, float capsule, float gap) {
    return static_cast<float>(shown - 1) * (dot + gap) + capsule;
  }

  // The capsule that makes `count` dots as long as `shown` of them.
  [[nodiscard]] inline float fillingCapsule(int count, int shown, float dot, float capsule, float gap) {
    return capsule + static_cast<float>(std::max(0, shown - std::max(1, count))) * (dot + gap);
  }

  struct Window {
    float length = 0.0F; // of the visible part
    float offset = 0.0F; // of the strip's part before it
  };

  // `total`: the whole strip. `centre`: the middle of the current workspace's capsule on it.
  [[nodiscard]] inline Window window(float total, float centre, float dot, float capsule, float gap, int shown = kShown) {
    const float most = length(shown, dot, capsule, gap);
    if (total <= most + 0.5F) {
      return {.length = total, .offset = 0.0F};
    }
    // Whole dots before the capsule: of an even number the odd one stands after it.
    const float before = static_cast<float>((shown - 1) / 2) * (dot + gap);
    return {.length = most, .offset = std::clamp(centre - capsule * 0.5F - before, 0.0F, total - most)};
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
