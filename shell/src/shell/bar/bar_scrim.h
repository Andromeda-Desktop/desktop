#pragma once

#include "design_tokens.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>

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
    std::array<Stop, 4> stops;
  };

  // Keep the dark contrast wash as designed. A bright wash must end inside the menu
  // body, not lighten the workspace. Keep its earlier opacity through the center
  // of the strip, then ease the tail to zero rather than clip it at full strength.
  [[nodiscard]] inline Gradient layout(Rect menu, float w, float h, bool vertical, bool fromEnd, bool bright) {
    const float reach = Tokens::componentBarScrimHeight;
    const float span = vertical ? menu.width : menu.height;
    const float size = std::max(0.0F, std::min(reach, bright ? span : (vertical ? w : h)));
    const float edge = bright ? Tokens::componentBarScrimBrightEdge : Tokens::componentBarScrimDarkEdge;
    const float mid = bright ? Tokens::componentBarScrimBrightMid : Tokens::componentBarScrimDarkMid;
    std::array stops{Stop{0.0F, edge}, Stop{0.5F, mid}, Stop{1.0F, 0.0F}, Stop{1.0F, 0.0F}};
    if (bright && size > 0.0F && size < reach) {
      const float fadeStart = std::min(0.65F * size, 0.5F * reach) / size;
      const float fadeAlpha = std::lerp(edge, mid, fadeStart * size * 2.0F / reach);
      stops = {Stop{0.0F, edge}, Stop{fadeStart, fadeAlpha},
               Stop{std::midpoint(fadeStart, 1.0F), 0.25F * fadeAlpha}, Stop{1.0F, 0.0F}};
    }
    if (fromEnd) {
      std::ranges::reverse(stops);
      for (auto& stop : stops) {
        stop.at = 1.0F - stop.at;
      }
    }

    Rect bounds = bright ? menu : Rect{0.0F, 0.0F, w, h};
    if (vertical) {
      bounds.x += fromEnd ? bounds.width - size : 0.0F;
      bounds.width = size;
    } else {
      bounds.y += fromEnd ? bounds.height - size : 0.0F;
      bounds.height = size;
    }
    return {bounds, stops};
  }

} // namespace bar_scrim
