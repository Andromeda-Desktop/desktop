#pragma once

#include "protocols/glass_role.h"
#include "render/core/color.h"
#include "render/core/image_file_loader.h"
#include "shell/auth/auth_layout.h"

#include <optional>
#include <span>

namespace desktop_cards {

  // An ink of a card's text that stands on bare glass, over a `fill` of its own (alpha 0 = none).
  struct CardInk {
    Color ink;
    Color fill{0.0F, 0.0F, 0.0F, 0.0F};
  };

  // What lies between a card's text and the picture: the compositor's glass of `glass`, else the card's own `fill`.
  struct CardGround {
    std::optional<glass::Range> glass;
    Color fill{0.0F, 0.0F, 0.0F, 0.0F};
  };

  // The colour behind a card at `area` of an sw x sh output, where the brightest tenth of it starts; empty for an
  // unknown picture.
  [[nodiscard]] std::optional<Color>
  cardBackdrop(const LumaGrid& screen, const AuthRect& area, float sw, float sh, const CardGround& ground);

  // The least black over `backdrop` that gives every ink 4.5:1.
  [[nodiscard]] float cardDim(const Color& backdrop, std::span<const CardInk> inks);

  // The least alpha of white, from `preferred` up, that gives 4.5:1 over `backdrop` under `dim` of black.
  [[nodiscard]] float cardInkAlpha(float preferred, const Color& backdrop, float dim);

} // namespace desktop_cards
