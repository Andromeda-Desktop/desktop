#pragma once

#include "protocols/glass_role.h"
#include "render/scene/node.h"

#include <cstdint>

// Ink of a bare bar, picked from the backdrop luminance under it. Light: white ink over the dark scrim.
enum class BarInk : std::uint8_t { Light, Dark };

// The ink of the backdrop alone, whatever the bar had before: one wallpaper, one ink. The compositor holds a change back
// until it lasts (compositor/src/layer/adapt_hold.h), so a backdrop near `flip` does not flicker.
[[nodiscard]] constexpr BarInk barInkOver(float luminance, float flip) noexcept {
  return glass::bareInk(luminance, flip) == glass::Ink::Black ? BarInk::Dark : BarInk::Light;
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
