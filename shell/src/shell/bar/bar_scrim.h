#pragma once

#include "design_tokens.h"

#include <algorithm>
#include <array>
#include <cmath>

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

  // The bright wash stays inside the bar body and keeps the full wash's ramp over its first bright_hold, then fades to 0.
  [[nodiscard]] inline Gradient layout(Rect menu, float w, float h, bool vertical, bool fromEnd, bool bright) {
    const float reach = Tokens::componentBarScrimHeight;
    const float midAt = Tokens::componentBarScrimMidAt;
    const float span = vertical ? menu.width : menu.height;
    const float size = std::max(0.0F, std::min(reach, bright ? span : (vertical ? w : h)));
    const float edge = bright ? Tokens::componentBarScrimBrightEdge : Tokens::componentBarScrimDarkEdge;
    const float mid = bright ? Tokens::componentBarScrimBrightMid : Tokens::componentBarScrimDarkMid;
    std::array stops{Stop{0.0F, edge}, Stop{midAt, mid}, Stop{1.0F, 0.0F}, Stop{1.0F, 0.0F}};
    if (bright && size > 0.0F) {
      const float hold = std::min(Tokens::componentBarScrimBrightHold * size, midAt * reach);
      stops[1] = {hold / size, std::lerp(edge, mid, hold / (midAt * reach))};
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
