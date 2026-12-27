#include "marks.h"

#include <cmath>
#include <cstdio>
#include <cstring>

using namespace viewer;

namespace {
  int failures = 0;
  void check(const char* what, bool ok) {
    if (!ok) {
      std::fprintf(stderr, "FAIL %s\n", what);
      ++failures;
    }
  }
} // namespace

int main() {
  check("a colour by its name", namedColor(kHighlightColors, "pink").rgb == 0xffa3cf);
  check("an unknown name is the first colour", namedColor(kHighlightColors, "beige").name == "yellow" && namedColor(kPenColors, "beige").name == "red");
  check("a note has no colours", markColors(2).empty());
  check("a line has the pen's", markColors(10).size() == kPenColors.size() && markColors(7).front().name == "red");

  // A note on a highlight, and two highlights over the same words.
  const std::vector<Mark> marks{{.area = {0, 0, 100, 20}, .id = 1, .kind = 1}, {.area = {10, 5, 20, 15}, .id = 2, .kind = 2},
                                {.area = {0, 0, 100, 20}, .id = 3, .kind = 1}};
  const auto idAt = [&](float x, float y) {
    const Mark* m = markAt(marks, x, y);
    return m != nullptr ? m->id : 0;
  };
  check("the note on the highlight", idAt(15, 10) == 2);
  check("the upper of two alike", idAt(50, 10) == 3);
  check("nothing beside them", idAt(150, 10) == 0);

  std::vector<std::uint8_t> bytes(marks.size() * sizeof(Mark));
  std::memcpy(bytes.data(), marks.data(), bytes.size());
  const auto read = readMarks(bytes, marks.size());
  check("the helper's records", read.size() == 3 && read[1].id == 2 && read[1].kind == 2 && read[1].area.x1 == 20);
  check("a short reply gives none", readMarks(bytes, marks.size() + 1).empty());

  // A box around a highlight: only its line is in the way.
  const std::vector<Mark> around{{.area = {40, 40, 60, 50}, .id = 1, .kind = 1}, {.area = {0, 0, 100, 100}, .id = 2, .kind = 11, .ends = {2, 2, 98, 98}, .pen = 2},
                                 {.area = {0, 0, 200, 200}, .id = 3, .kind = 9, .ends = {200, 0, 0, 200}, .pen = 2}};
  const auto on = [&](float x, float y) {
    const Mark* m = markAt(around, x, y);
    return m != nullptr ? m->id : 0;
  };
  check("the highlight in the box", on(45, 45) == 1);
  check("the box by its side", on(50, 5) == 2);
  check("nothing inside the box", on(20, 20) == 0);
  check("the arrow on its line", on(150, 50) == 3);
  check("nothing beside the arrow", on(180, 180) == 0);
  check("a circle by its line", distanceTo(12, {0, 0, 100, 50}, 100, 25) < 0.1F && distanceTo(12, {0, 0, 100, 50}, 50, 25) > 24);

  const RectF level = drawnTo(10, {0, 0, 100, 2}, false);
  check("a line that is nearly level is level", level.y1 == 0 && level.x1 == 100);
  check("one that slopes stays", drawnTo(10, {0, 0, 100, 20}, false).y1 == 20);
  const RectF even = drawnTo(9, {0, 0, 100, 90}, true);
  check("an even arrow goes at 45 degrees", std::abs(even.x1 - even.y1) < 0.01F && even.x1 > 90);
  const RectF square = drawnTo(11, {50, 50, 80, 10}, true);
  check("an even box is a square, to the side it was drawn to", square.x1 == 90 && square.y1 == 10);

  return failures == 0 ? 0 : 1;
}
