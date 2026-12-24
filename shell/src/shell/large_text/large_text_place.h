#pragma once

#include <algorithm>

struct LargeTextSpot {
  int x = 0;
  int y = 0;
  bool operator==(const LargeTextSpot&) const = default;
};

// Where a card starts along one axis: `gap` past the pointer, before it when the output ends first, and on the roomier
// side but kept on the output when neither holds it. `edge` is what stays free at the output's border.
[[nodiscard]] constexpr int largeTextAxis(int pointer, int size, int extent, int gap, int edge) {
  const int after = pointer + gap;
  if (after + size <= extent - edge) {
    return after;
  }
  const int before = pointer - gap - size;
  if (before >= edge) {
    return before;
  }
  return std::clamp(pointer > extent / 2 ? before : after, edge, std::max(edge, extent - edge - size));
}

// How far the card stays from the pointer: `offset` is drawn for a pointer of `drawnFor` pixels, and a larger one adds
// what it grew by, so it never covers the card.
[[nodiscard]] constexpr int largeTextGap(float offset, int pointerSize, float drawnFor) {
  return static_cast<int>(offset + std::max(0.0F, static_cast<float>(pointerSize) - drawnFor) + 0.5F);
}

// The card's top left corner for a pointer at (x, y) of the output: right and below where there is room.
[[nodiscard]] constexpr LargeTextSpot placeLargeText(
    int x, int y, int width, int height, int outputWidth, int outputHeight, int gapX, int gapY, int edge
) {
  return {largeTextAxis(x, width, outputWidth, gapX, edge), largeTextAxis(y, height, outputHeight, gapY, edge)};
}
