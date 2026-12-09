#include "shell/bar/bar_scrim.h"

#include <cmath>
#include <cstdlib>

namespace {

  float alphaAt(const bar_scrim::Gradient& gradient, float coordinate, bool vertical) {
    const float origin = vertical ? gradient.bounds.x : gradient.bounds.y;
    const float extent = vertical ? gradient.bounds.width : gradient.bounds.height;
    if (extent <= 0.0F || coordinate < origin || coordinate > origin + extent) {
      return 0.0F;
    }
    const float t = (coordinate - origin) / extent;
    for (std::size_t i = 1; i < gradient.stops.size(); ++i) {
      const auto a = gradient.stops[i - 1];
      const auto b = gradient.stops[i];
      if (t <= b.at && b.at > a.at) {
        return std::lerp(a.alpha, b.alpha, (t - a.at) / (b.at - a.at));
      }
    }
    return gradient.stops.back().alpha;
  }

  float previousAlpha(float depth, float edge, float mid) {
    const float t = depth / Tokens::componentBarScrimHeight;
    return t >= 1.0F ? 0.0F
        : t > 0.5F  ? std::lerp(mid, 0.0F, 2.0F * t - 1.0F)
                    : std::lerp(edge, mid, 2.0F * t);
  }

  void near(float actual, float expected) {
    if (std::abs(actual - expected) > 0.0001F) {
      std::abort();
    }
  }

} // namespace

int main() {
  for (float scale : {1.0F, 1.25F, 1.5F, 2.0F}) {
    for (bool vertical : {false, true}) {
      for (bool fromEnd : {false, true}) {
        for (float thickness : {24.0F, 32.0F, 36.0F, 56.0F, 64.0F}) {
          // Offset menu body includes configurable edge/ends inset and a reserved bleed on its inward side.
          const auto menu = vertical ? bar_scrim::Rect{11.0F, 6.0F, thickness, 120.0F}
                                     : bar_scrim::Rect{6.0F, 11.0F, 120.0F, thickness};
          const float w = vertical ? 96.0F : 140.0F;
          const float h = vertical ? 140.0F : 96.0F;
          const auto white = bar_scrim::layout(menu, w, h, vertical, fromEnd, true);
          const auto black = bar_scrim::layout(menu, w, h, vertical, fromEnd, false);
          const auto at = [&](float depth) { return 11.0F + (fromEnd ? thickness - depth : depth); };
          const float oldEdge = Tokens::componentBarScrimBrightEdge;
          const float oldMid = Tokens::componentBarScrimBrightMid;
          near(alphaAt(white, at(-0.5F / scale), vertical), 0.0F); // gutter
          near(alphaAt(white, at(thickness + 0.5F / scale), vertical), 0.0F); // workspace
          near(alphaAt(white, at(thickness), vertical), 0.0F);
          float last = 1.0F;
          for (float depth = 0.5F / scale; depth < thickness; depth += 1.0F / scale) {
            const float value = alphaAt(white, at(depth), vertical);
            if (value > last + 0.0001F) {
              std::abort();
            }
            if (depth >= 0.4F * thickness && depth <= 0.55F * thickness) {
              // The icon/label center retains the original contrast, even over a dark tree on a bright backdrop.
              const float old = previousAlpha(depth, oldEdge, oldMid);
              for (float backdrop : {0.04F, 0.32F, 0.88F}) {
                near(std::lerp(backdrop, 1.0F, value), std::lerp(backdrop, 1.0F, old));
              }
            }
            last = value;
          }
          if (thickness < Tokens::componentBarScrimHeight) {
            if (alphaAt(white, at(thickness - 0.5F / scale), vertical) >=
                previousAlpha(thickness - 0.5F / scale, oldEdge, oldMid)) {
              std::abort();
            }
          }
          for (float depth : {0.0F, 7.0F, 28.0F, 40.0F, 56.0F}) {
            const float darkCoordinate = fromEnd ? (vertical ? w : h) - depth : depth;
            near(alphaAt(black, darkCoordinate, vertical),
                 previousAlpha(depth, Tokens::componentBarScrimDarkEdge, Tokens::componentBarScrimDarkMid));
          }
        }
      }
    }
  }
  // A bar body one pixel thinner than the full wash looks the same as the full wash.
  {
    const float reach = Tokens::componentBarScrimHeight;
    const auto thinner = bar_scrim::layout({0.0F, 0.0F, 120.0F, reach - 1.0F}, 120.0F, 96.0F, false, false, true);
    const auto full = bar_scrim::layout({0.0F, 0.0F, 120.0F, reach}, 120.0F, 96.0F, false, false, true);
    for (float fraction : {0.25F, 0.5F, 0.75F, 0.9F}) {
      if (std::abs(alphaAt(thinner, fraction * (reach - 1.0F), false) - alphaAt(full, fraction * reach, false)) > 0.01F) {
        std::abort();
      }
    }
  }
  // Layout has not established a menu body yet; do not fall back to a full-surface white band.
  near(alphaAt(bar_scrim::layout({}, 128.0F, 56.0F, false, false, true), 0.0F, false), 0.0F);
}
