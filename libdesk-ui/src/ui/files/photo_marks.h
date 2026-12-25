#pragma once

#include "ui/files/photo_edit.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

// What people draw on a photo and what they hide in it. The editor and the saved file draw with the same code; only the
// scale differs.
namespace photo_marks {

  using photo_edit::Mark;
  using photo_edit::Point;

  inline constexpr float kCorner = 0.004F; // of a hidden part, in lengths of the photo's longer side

  // How the photo stands: pixels per length of its longer side, and its tilt.
  struct View {
    float scale = 1.0F;
    float degrees = 0.0F;
    bool operator==(const View&) const = default;
  };
  // Pixels from the photo's middle.
  struct Area {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
  };

  [[nodiscard]] Point turned(Point p, float degrees);
  // Half the size of a text or of a mark with a frame.
  [[nodiscard]] Point halfOf(const Mark& mark);
  [[nodiscard]] Point middleOf(const Mark& mark);
  // The corners of what a mark covers, in its own turn: top left, top right, bottom right, bottom left.
  [[nodiscard]] std::array<Point, 4> cornersOf(const Mark& mark);
  void move(Mark& mark, float dx, float dy);
  // The last mark at a place, `reach` around lines; -1 = none.
  [[nodiscard]] int markAt(const std::vector<Mark>& marks, Point p, float reach, bool hiding);

  [[nodiscard]] Area areaOf(const Mark& mark, View view);
  // The area's pixels: 4 bytes each, blue first, colour already times alpha. A blur has none: blurred() does it.
  [[nodiscard]] std::vector<std::uint8_t> drawn(const Mark& mark, View view, Area area);
  // What a blur shows, as a small picture to stretch over it. It holds a few averages of the part and nothing else, so
  // what was there cannot be worked out again.
  [[nodiscard]] photo_edit::Picture blurred(const std::uint8_t* rgba, photo_edit::Size photo, const photo_edit::Recipe& recipe, const Mark& mark);

  // photo_edit::render with the marks on it.
  [[nodiscard]] photo_edit::Picture finished(const std::uint8_t* rgba, photo_edit::Size photo, const photo_edit::Recipe& recipe);

} // namespace photo_marks
