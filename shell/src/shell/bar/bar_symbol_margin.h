#pragma once

#include "render/core/renderer.h"
#include "render/text/glyph_ink.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <string_view>
#include <utility>

// A bar symbol is drawn inside a square box and leaves a different blank at its sides: a Bluetooth rune half the box, a
// camera almost none. The bar places its items by what is drawn, so every gap looks the same (rulebook 9.1).
namespace bar_symbol_margin {

  // For a widget that is one symbol: the one its place in the row is measured by, by widget type. Another state may be a
  // little wider or narrower and then sits in the middle of the same place, so a change of state moves nothing.
  // An empty name: the symbol it shows, which the user picks. nullopt: the widget keeps its whole box.
  [[nodiscard]] inline std::optional<std::string_view> symbolOf(std::string_view type) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 10> kSymbols{{
        {"network", "wifi"},
        {"bluetooth", "bluetooth"},
        {"volume", "volume-high"},
        {"notifications", "bell"},
        {"launcher", ""},
        {"control-center", ""},
        {"clipboard", "clipboard"},
        {"screenshot", ""},
        {"dock_trash", ""},
        {"shelf", ""},
    }};
    if (type.starts_with("island_")) {
      type.remove_prefix(std::string_view("island_").size());
    }
    for (const auto& [widget, symbol] : kSymbols) {
      if (widget == type) {
        return symbol;
      }
    }
    return std::nullopt;
  }

  // Wider boxes are hover cells (the Windows taskbar's 40) and keep their width.
  inline constexpr float kWidestBox = 24.0F;

  // The drawn part of a symbol, in the square of `size` it is drawn in.
  struct Drawn {
    float size = 0.0F;
    float left = 0.0F;
    float right = 0.0F;
  };

  [[nodiscard]] inline Drawn drawn(Renderer& renderer, char32_t symbol, float size) {
    if (const auto sides = glyph_ink::symbolSides(symbol); sides.has_value()) {
      return {.size = size, .left = sides->left * size, .right = sides->right * size};
    }
    // The icon font centres its glyphs by what is drawn.
    const TextMetrics metrics = renderer.measureGlyph(symbol, size);
    const float width = metrics.right - metrics.left;
    const float left = (size - width) * 0.5F;
    return {.size = size, .left = left, .right = left + width};
  }

  struct Blank {
    float left = 0.0F;
    float right = 0.0F;
  };

  // The blank before and after the drawn part of a symbol whose square sits in the middle of `box`. Whole device
  // pixels, so the symbol stays as sharp as in its box.
  [[nodiscard]] inline Blank blank(float box, const Drawn& symbol, float renderScale) {
    const float rs = std::max(1.0F, renderScale);
    const float square = (box - symbol.size) * 0.5F;
    const auto whole = [rs](float px) { return std::floor(std::max(0.0F, px) * rs + 0.01F) / rs; };
    return {.left = whole(square + symbol.left), .right = whole(square + symbol.size - symbol.right)};
  }

} // namespace bar_symbol_margin
