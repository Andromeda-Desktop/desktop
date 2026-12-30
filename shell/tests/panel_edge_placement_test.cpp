#include "shell/panel/panel_edge_placement.h"
#include "tests/test_main.h"

using shell::panel_edge_placement::rightMargin;

TEST_MAIN(panel_edge_placement) {
  // 400px card near the right with 32px bleed; its body ends 8px from the edge.
  constexpr int output = 1280;
  constexpr int panelX = 872;
  constexpr int panelWidth = 400;
  constexpr int bleed = 32;
  constexpr int surfaceX = panelX - bleed;
  constexpr int surfaceWidth = panelWidth + 2 * bleed;
  constexpr auto margin = rightMargin(output, surfaceX, surfaceWidth, panelX, panelWidth);
  static_assert(margin == -24);
  static_assert(output - *margin - surfaceWidth == surfaceX);
  // A left dock doesn't move the usable right edge. A right dock moves it
  // inwards, and the card still keeps its inset exactly relative to that edge.
  constexpr int usableRight = output - 48;
  static_assert(usableRight - *margin - surfaceWidth + bleed + panelWidth == usableRight - 8);
  static_assert(!rightMargin(output, 4, surfaceWidth, 4 + bleed, panelWidth));
  static_assert(!rightMargin(output, 408, surfaceWidth, 440, panelWidth)); // centered
  static_assert(!rightMargin(0, 0, surfaceWidth, 0, panelWidth));
  return 0;
}
