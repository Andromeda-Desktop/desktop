#include "marks.h"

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
  check("a colour by its name", highlightColor("pink").rgb == 0xffa3cf);
  check("an unknown name is the first colour", highlightColor("beige").name == "yellow");
  check("a colour of another app has no name", highlightColor(0x123456U) == nullptr);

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

  return failures == 0 ? 0 : 1;
}
