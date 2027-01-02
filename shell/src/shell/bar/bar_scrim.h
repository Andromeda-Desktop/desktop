#pragma once

#include "design_tokens.h"
#include "tokens/bar_scrim.h"

#include <algorithm>
#include <array>
#include <cmath>

// The shade behind the white ink of a bar with no surface: dark at the screen edge, gone at the token's height.
namespace bar_scrim {

  struct Rect {
    float x = 0.0F;
    float y = 0.0F;
    float width = 0.0F;
    float height = 0.0F;
  };

  struct Stop {
    float at;
    float alpha;
  };

  struct Gradient {
    Rect bounds;
    std::array<Stop, 3> stops;
  };

  // `w` and `h` are the bar surface's; `fromEnd`: the screen edge is its bottom or its right.
  [[nodiscard]] inline Gradient layout(float w, float h, bool vertical, bool fromEnd) {
    const float extent = vertical ? w : h;
    const float size = std::max(0.0F, std::min(Tokens::componentBarScrimHeight, extent));
    std::array stops{Stop{0.0F, Tokens::componentBarScrimDarkEdge},
                     Stop{Tokens::componentBarScrimMidAt, Tokens::componentBarScrimDarkMid}, Stop{1.0F, 0.0F}};
    if (fromEnd) {
      std::ranges::reverse(stops);
      for (auto& stop : stops) {
        stop.at = 1.0F - stop.at;
      }
    }
    const float start = fromEnd ? extent - size : 0.0F;
    return {vertical ? Rect{start, 0.0F, size, h} : Rect{0.0F, start, w, size}, stops};
  }

  // The alpha `depth` px from the screen edge.
  [[nodiscard]] inline float alphaAt(float depth) noexcept {
    const float at = std::clamp(depth / Tokens::componentBarScrimHeight, 0.0F, 1.0F);
    const float mid = Tokens::componentBarScrimMidAt;
    return at < mid ? std::lerp(Tokens::componentBarScrimDarkEdge, Tokens::componentBarScrimDarkMid, at / mid)
                    : std::lerp(Tokens::componentBarScrimDarkMid, 0.0F, (at - mid) / (1.0F - mid));
  }

} // namespace bar_scrim
