#pragma once

#include "render/scene/node.h"

#include <cstdint>

// Ink of a bare bar, picked from the backdrop luminance under it. Light: white ink over the dark scrim.
enum class BarInk : std::uint8_t { Light, Dark };

// Flips only past `flip` by more than `deadband`, so a backdrop near the threshold does not flicker.
[[nodiscard]] constexpr BarInk nextBarInk(BarInk ink, float luminance, float flip, float deadband) noexcept {
  if (ink == BarInk::Light && luminance > flip + deadband) {
    return BarInk::Dark;
  }
  if (ink == BarInk::Dark && luminance < flip - deadband) {
    return BarInk::Light;
  }
  return ink;
}

// Whether a bare bar's ink follows the backdrop under it. Reduce Transparency paints the bar's solid body over the
// backdrop, so the ink must read on that body (the root's glass tone) instead: dark ink picked from a bright wallpaper
// was unreadable on the dark solid bar.
[[nodiscard]] constexpr bool barInkFollowsBackdrop(bool bare, bool reduceTransparency) noexcept {
  return bare && !reduceTransparency;
}

// The dark palette carries white ink.
[[nodiscard]] constexpr PaletteTone barInkTone(BarInk ink) noexcept {
  return ink == BarInk::Light ? PaletteTone::Dark : PaletteTone::Light;
}
