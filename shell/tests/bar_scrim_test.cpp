#include "shell/bar/bar_scrim.h"
#include "tests/test_main.h"

#include "tokens/bar_scrim.h"

#include <cmath>
#include <cstdlib>

namespace {

  void require(bool ok) {
    if (!ok) {
      std::abort();
    }
  }

  bool near(float a, float b) { return std::abs(a - b) < 0.0001F; }

} // namespace

// The shade is darkest at the screen edge and gone at its inner end, whichever edge the bar stands on.
TEST_MAIN(bar_scrim) {
  for (const bool vertical : {false, true}) {
    for (const bool fromEnd : {false, true}) {
      for (const float extent : {24.0F, 56.0F, 96.0F}) {
        const float w = vertical ? extent : 1280.0F;
        const float h = vertical ? 720.0F : extent;
        const auto [bounds, stops] = bar_scrim::layout(w, h, vertical, fromEnd);
        const float size = std::min(extent, Tokens::componentBarScrimHeight);
        require(near(vertical ? bounds.width : bounds.height, size));
        require(near(vertical ? bounds.height : bounds.width, vertical ? h : w));
        const float start = vertical ? bounds.x : bounds.y;
        require(near(fromEnd ? start + size : start, fromEnd ? extent : 0.0F));
        const auto& edge = fromEnd ? stops.back() : stops.front();
        const auto& inner = fromEnd ? stops.front() : stops.back();
        require(near(edge.at, fromEnd ? 1.0F : 0.0F) && near(edge.alpha, Tokens::componentBarScrimDarkEdge));
        require(near(inner.at, fromEnd ? 0.0F : 1.0F) && inner.alpha == 0.0F);
        for (std::size_t i = 1; i < stops.size(); ++i) {
          require(stops[i - 1].at <= stops[i].at);
          require(fromEnd ? stops[i - 1].alpha <= stops[i].alpha : stops[i - 1].alpha >= stops[i].alpha);
        }
      }
    }
  }
  return 0;
}
