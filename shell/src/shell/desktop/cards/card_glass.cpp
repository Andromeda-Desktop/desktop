#include "shell/desktop/cards/card_glass.h"

#include "ui/contrast.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace desktop_cards {

  namespace {

    constexpr double kContrast = 4.5;
    constexpr int kSteps = 100;

    // The alpha blends over the encoded picture, as the GPU draws it.
    bool holds(const CardInk& ink, const Color& backdrop, float dim) {
      const Color dimmed = lerpColor(backdrop, Color{0.0F, 0.0F, 0.0F, 1.0F}, dim);
      const Color behind = lerpColor(dimmed, Color{ink.fill.r, ink.fill.g, ink.fill.b, 1.0F}, ink.fill.a);
      const Color text = lerpColor(behind, Color{ink.ink.r, ink.ink.g, ink.ink.b, 1.0F}, ink.ink.a);
      return contrastRatio(text, behind) >= kContrast;
    }

    float grey(const Color& colour) { return greyOfLuminance(relativeLuminance(colour)); }

  } // namespace

  std::optional<Color>
  cardBackdrop(const LumaGrid& screen, const AuthRect& area, float sw, float sh, const CardGround& ground) {
    if (screen.empty() || sw <= 0.0F || sh <= 0.0F) {
      return std::nullopt;
    }
    const AuthCells under = authCellsUnder(screen, area, sw, sh);
    // What shows over each cell under the card: its three channels and its brightness.
    std::array<LumaGrid, 4> shown;
    for (LumaGrid& grid : shown) {
      grid = {.columns = under.right - under.left, .rows = under.bottom - under.top, .cells = {}};
      grid.cells.reserve(static_cast<std::size_t>(grid.columns) * static_cast<std::size_t>(grid.rows));
    }
    const int cells = shown[0].columns * shown[0].rows;
    for (int i = 0; i < cells; ++i) {
      const auto cell = static_cast<std::size_t>(
          ((under.top + i / shown[0].columns) * screen.columns) + under.left + (i % shown[0].columns)
      );
      std::array<float, 3> colour{};
      for (std::size_t i = 0; i < colour.size(); ++i) {
        const std::uint8_t byte = screen.colours.empty() ? screen.cells[cell] : screen.colours[cell][i];
        colour[i] = static_cast<float>(byte) / 255.0F;
      }
      if (ground.glass.has_value()) {
        colour = glass::face(*ground.glass, glass::Ink::White, colour);
      } else {
        const std::array<float, 3> fill{ground.fill.r, ground.fill.g, ground.fill.b};
        for (std::size_t i = 0; i < colour.size(); ++i) {
          colour[i] = std::lerp(colour[i], fill[i], ground.fill.a);
        }
      }
      const std::array<float, 4> values{
          colour[0], colour[1], colour[2], grey({colour[0], colour[1], colour[2], 1.0F})
      };
      for (std::size_t i = 0; i < shown.size(); ++i) {
        shown[i].cells.push_back(static_cast<std::uint8_t>(std::lround(std::clamp(values[i], 0.0F, 1.0F) * 255.0F)));
      }
    }
    std::array<float, 4> top{};
    for (std::size_t i = 0; i < shown.size(); ++i) {
      top[i] = authBackdropGrey(shown[i], {0.0F, 0.0F, sw, sh}, sw, sh);
    }
    // The hue of the channels at the brightness of the brightest tenth.
    const float own = grey({top[0], top[1], top[2], 1.0F});
    const float scale = own > 0.0F ? top[3] / own : 0.0F;
    return Color{
        std::min(1.0F, top[0] * scale), std::min(1.0F, top[1] * scale), std::min(1.0F, top[2] * scale), 1.0F
    };
  }

  float cardDim(const Color& backdrop, std::span<const CardInk> inks) {
    for (int step = 0; step < kSteps; ++step) {
      const float dim = static_cast<float>(step) / kSteps;
      if (std::ranges::all_of(inks, [&](const CardInk& ink) { return holds(ink, backdrop, dim); })) {
        return dim;
      }
    }
    return 1.0F;
  }

  float cardInkAlpha(float preferred, const Color& backdrop, float dim) {
    for (int step = static_cast<int>(std::ceil(preferred * kSteps - 1e-3F)); step < kSteps; ++step) {
      const float alpha = static_cast<float>(step) / kSteps;
      if (holds({.ink = {1.0F, 1.0F, 1.0F, alpha}}, backdrop, dim)) {
        return alpha;
      }
    }
    return 1.0F;
  }

} // namespace desktop_cards
