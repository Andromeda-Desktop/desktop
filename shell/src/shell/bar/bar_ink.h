#pragma once

#include "protocols/glass_role.h"
#include "render/scene/node.h"

#include <cstdint>
#include <optional>

// Ink of a full-width bar, picked from the backdrop luminance under it. Light: white ink, over a dark body or scrim.
enum class BarInk : std::uint8_t { Light, Dark };

// The ink of the backdrop alone, whatever the bar had before: one wallpaper, one ink. The compositor holds a change back
// until it lasts (compositor/src/layer/adapt_hold.h), so a backdrop near `flip` does not flicker.
[[nodiscard]] constexpr BarInk barInkOver(float luminance, float flip) noexcept {
  return glass::bareInk(luminance, flip) == glass::Ink::Black ? BarInk::Dark : BarInk::Light;
}

// The body tint from which label_1 keeps 4.5:1 over a black and a white backdrop, in both schemes: light glass needs
// 0.52, dark glass 0.615.
inline constexpr float kBarBodyCarriesInk = 0.62F;

// Whether a bar's ink follows the backdrop under it. The ink of islands is their glass's; a body that carries its ink
// (Reduce Transparency's among them) keeps the scheme.
[[nodiscard]] constexpr bool barInkFollowsBackdrop(bool islands, float bodyTint, bool reduceTransparency) noexcept {
  return !islands && bodyTint < kBarBodyCarriesInk && !reduceTransparency;
}

// The tone of a bar whose ink follows the backdrop, its body's too: the dark palette carries white ink. Before the first
// measurement a bare bar has white ink, which its scrim carries, and a bar with a body the scheme's.
[[nodiscard]] constexpr PaletteTone barInkTone(std::optional<BarInk> ink, bool bare) noexcept {
  if (!ink.has_value()) {
    return bare ? PaletteTone::Dark : PaletteTone::Scheme;
  }
  return *ink == BarInk::Light ? PaletteTone::Dark : PaletteTone::Light;
}
