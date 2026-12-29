#pragma once

#include "design_tokens.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>

// The live island with its pill and its card as two shapes, in layout px: in a left or right bar lane (DESIGN.md
// "Vertical-bar live island") the card opens sideways, beside the pills of a top or bottom bar it opens below or above.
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

  // Where the card opens, seen from the pill.
  enum class Opens : std::uint8_t { Right, Left, Below, Above };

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

  // Under (or over) the clock pill of a bar row: 8 from it, centred on it, so nothing beside the pill is covered.
  [[nodiscard]] inline Box dropCard(const Box& pill, float w, float h, bool above) noexcept {
    return {
        .x = std::round(pill.x + (pill.w - w) * 0.5F),
        .y = above ? pill.y - kCardGap - h : pill.y + pill.h + kCardGap,
        .w = w,
        .h = h,
    };
  }

  // The gap between the pill and its card, as long as the pill: input there keeps the hover while the pointer crosses.
  [[nodiscard]] constexpr Box gap(const Box& pill, Opens opens) noexcept {
    switch (opens) {
    case Opens::Left: return {.x = pill.x - kCardGap, .y = pill.y, .w = kCardGap, .h = pill.h};
    case Opens::Below: return {.x = pill.x, .y = pill.y + pill.h, .w = pill.w, .h = kCardGap};
    case Opens::Above: return {.x = pill.x, .y = pill.y - kCardGap, .w = pill.w, .h = kCardGap};
    case Opens::Right: break;
    }
    return {.x = pill.x + pill.w, .y = pill.y, .w = kCardGap, .h = pill.h};
  }

  // Preserve the intentional hover bridge only over the part of the gap that connects the two visible faces.
  [[nodiscard]] constexpr Box hoverBridge(const Box& pill, const Box& card, Opens opens) noexcept {
    const Box strip = gap(pill, opens);
    const bool row = opens == Opens::Below || opens == Opens::Above;
    float x0 = row ? std::max(strip.x, card.x) : strip.x;
    float x1 = row ? std::min(strip.x + strip.w, card.x + card.w) : strip.x + strip.w;
    float y0 = row ? strip.y : std::max(strip.y, card.y);
    float y1 = row ? strip.y + strip.h : std::min(strip.y + strip.h, card.y + card.h);
    switch (opens) {
    case Opens::Right: x1 = std::min(x1, card.x); break;
    case Opens::Left: x0 = std::max(x0, card.x + card.w); break;
    case Opens::Below: y1 = std::min(y1, card.y); break;
    case Opens::Above: y0 = std::max(y0, card.y + card.h); break;
    }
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

  // Where a layer surface sits on its output, in logical px: at an anchored edge with its margin, centred without one.
  struct Placement {
    float outputW = 0.0F;
    float outputH = 0.0F;
    float surfaceW = 0.0F;
    float surfaceH = 0.0F;
    std::optional<float> top;
    std::optional<float> right;
    std::optional<float> bottom;
    std::optional<float> left;
  };

  // `box` of the surface, in layout px of `scale`, as the output sees it.
  [[nodiscard]] constexpr Box onOutput(const Box& box, float scale, const Placement& at) noexcept {
    const float x = at.left ? *at.left : at.right ? at.outputW - *at.right - at.surfaceW : (at.outputW - at.surfaceW) * 0.5F;
    const float y = at.top ? *at.top : at.bottom ? at.outputH - *at.bottom - at.surfaceH : (at.outputH - at.surfaceH) * 0.5F;
    return {.x = x + box.x * scale, .y = y + box.y * scale, .w = box.w * scale, .h = box.h * scale};
  }

  [[nodiscard]] constexpr bool overlap(const Box& a, const Box& b) noexcept {
    return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
  }

  // The island's input boxes for one frame. `cur` is the drawn frame and `target` its morph target. Both take input, so a
  // pointer that heads for a growing card or sits on a pill a spring overshoots past stays inside. An island with
  // a card of its own (`pill` set) keeps its pill and the gap to the card while a card is shown or still shrinking (`cardOut`).
  [[nodiscard]] inline std::vector<Box> inputBoxes(
      const Box& cur, const Box& target, const std::optional<Box>& pill, bool cardOut, Opens opens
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
      add(hoverBridge(*pill, cur, opens));
      add(hoverBridge(*pill, target, opens));
      add(cur);
      add(target);
    }
    return boxes;
  }

  [[nodiscard]] constexpr float surfaceWidth(float pad, float pillW, float cardW) noexcept {
    return pad + pillW + kCardGap + cardW;
  }

} // namespace island_lane
