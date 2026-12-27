#pragma once

#include <algorithm>
#include <cmath>
#include <utility>

// What a copy shows of a video: its picture turned, and then a part of that.
namespace video_cut {

  struct View {
    int turns = 0; // quarters clockwise, 0 to 3
    // The part, as shares of the turned picture.
    double left = 0.0;
    double top = 0.0;
    double width = 1.0;
    double height = 1.0;
    bool operator==(const View&) const = default;
    [[nodiscard]] bool whole() const { return width >= 1.0 && height >= 1.0; }
  };

  // Pixels as they are stored in a file.
  struct StoredRect {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    bool operator==(const StoredRect&) const = default;
  };

  // Where a view lies in the stored picture, whose file asks for `storedTurns` quarters clockwise by itself. Even numbers:
  // most videos store the colour of two by two pixels together.
  [[nodiscard]] inline StoredRect storedRect(const View& view, int width, int height, int storedTurns) {
    double left = view.left;
    double top = view.top;
    double across = view.width;
    double down = view.height;
    for (int i = ((view.turns + storedTurns) % 4 + 4) % 4; i > 0; --i) {
      const double before = left;
      left = top;
      top = 1.0 - (before + across);
      std::swap(across, down);
    }
    const auto side = [](double from, double share, int size) {
      const int all = size / 2 * 2;
      const int length = std::clamp(static_cast<int>(std::lround(share * size / 2.0)) * 2, std::min(2, all), all);
      const int at = std::clamp(static_cast<int>(std::lround(from * size / 2.0)) * 2, 0, all - length);
      return std::pair{at, length};
    };
    const auto [x, w] = side(left, across, width);
    const auto [y, h] = side(top, down, height);
    return {.x = x, .y = y, .width = w, .height = h};
  }

} // namespace video_cut
