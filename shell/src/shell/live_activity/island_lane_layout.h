#pragma once

#include "design_tokens.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

// The live island in a left or right bar lane (DESIGN.md "Vertical-bar live island"), in layout px.
namespace island_lane {

  inline constexpr const float& kCardGap = Tokens::spaceP8;   // pill to the expanded card
  inline constexpr const float& kSymbolPad = Tokens::spaceP8; // pill end next to a glyph, a dot or the art
  inline constexpr const float& kTextPad = Tokens::spaceP12;  // pill end next to text

  struct Box {
    float x = 0.0F;
    float y = 0.0F;
    float w = 0.0F;
    float h = 0.0F;
  };

  // The pill is as wide as the bar: `barThickness` in logical px, `scale` the bar's content scale.
  [[nodiscard]] constexpr float pillWidth(float barThickness, float scale, float cap) noexcept {
    return std::min(barThickness / scale, cap);
  }

  struct Length {
    float height = 0.0F;
    float padTop = 0.0F;
  };

  // The pill hugs its stacked content: 12 at a text end, 8 at a symbol end.
  [[nodiscard]] constexpr Length pillLength(float content, bool textFirst, bool textLast) noexcept {
    const float top = textFirst ? kTextPad : kSymbolPad;
    return {.height = top + content + (textLast ? kTextPad : kSymbolPad), .padTop = top};
  }

  // `pad`: surface columns between the screen-side surface edge and the pill. The surface is centred on the output.
  [[nodiscard]] inline Box pill(float surfaceW, float surfaceH, float pad, float w, float h, bool right) noexcept {
    return {.x = right ? surfaceW - pad - w : pad, .y = std::round((surfaceH - h) * 0.5F), .w = w, .h = h};
  }

  // An expanded face grows sideways: 8 from the pill, top edges equal, inside the surface.
  [[nodiscard]] inline Box card(const Box& pill, float surfaceH, float w, float h, bool right) noexcept {
    return {
        .x = right ? pill.x - kCardGap - w : pill.x + pill.w + kCardGap,
        .y = std::clamp(pill.y, 0.0F, std::max(0.0F, surfaceH - h)),
        .w = w,
        .h = h,
    };
  }

  // The gap between the pill and its card, on the pill's rows: input there keeps the hover while the pointer crosses.
  [[nodiscard]] constexpr Box gap(const Box& pill, bool right) noexcept {
    return {.x = right ? pill.x - kCardGap : pill.x + pill.w, .y = pill.y, .w = kCardGap, .h = pill.h};
  }

  // Preserve the intentional hover bridge only over the part of the gap that connects the two visible faces.
  [[nodiscard]] constexpr Box hoverBridge(const Box& pill, const Box& card, bool right) noexcept {
    const Box strip = gap(pill, right);
    const float x0 = right ? std::max(strip.x, card.x + card.w) : strip.x;
    const float x1 = right ? strip.x + strip.w : std::min(strip.x + strip.w, card.x);
    const float y0 = std::max(strip.y, card.y);
    const float y1 = std::min(strip.y + strip.h, card.y + card.h);
    return {x0, y0, std::max(0.0F, x1 - x0), std::max(0.0F, y1 - y0)};
  }

  struct PixelBox {
    int x, y, w, h;
  };

  // Quantize edges, not widths, so adjacent rectangles share a boundary even at fractional UI scales.
  [[nodiscard]] inline PixelBox inputPixels(const Box& box, float scale) noexcept {
    const auto pixel = [scale](float v) { return static_cast<int>(std::round(v * scale)); };
    const int x = pixel(box.x);
    const int y = pixel(box.y);
    return {x, y, pixel(box.x + box.w) - x, pixel(box.y + box.h) - y};
  }

  // The island's input boxes for one frame. `cur` is the drawn frame and `target` its morph target. Both take input, so a
  // pointer that heads for a growing card or sits on a pill a spring overshoots past stays inside. A lane island
  // (`pill` set) keeps its pill and the gap to the card while a card is shown or still shrinking (`cardOut`).
  [[nodiscard]] inline std::vector<Box> inputBoxes(
      const Box& cur, const Box& target, const std::optional<Box>& pill, bool cardOut, bool right
  ) {
    std::vector<Box> boxes;
    const auto add = [&boxes](const Box& box) {
      const bool known = std::ranges::any_of(boxes, [&](const Box& b) {
        return b.x == box.x && b.y == box.y && b.w == box.w && b.h == box.h;
      });
      if (box.w > 0.0F && box.h > 0.0F && !known) {
        boxes.push_back(box);
      }
    };
    if (!pill) {
      add(cur);
      add(target);
      return boxes;
    }
    add(*pill);
    if (cardOut) {
      add(hoverBridge(*pill, cur, right));
      add(hoverBridge(*pill, target, right));
      add(cur);
      add(target);
    }
    return boxes;
  }

  [[nodiscard]] constexpr float surfaceWidth(float pad, float pillW, float cardW) noexcept {
    return pad + pillW + kCardGap + cardW;
  }

} // namespace island_lane
