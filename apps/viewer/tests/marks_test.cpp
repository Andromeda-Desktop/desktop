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

  using enum Edit::Change;
  const auto edit = [](std::uint32_t id, Edit::Change change) { return Edit{.id = id, .change = change}; };
  // Mark 7 was in the file, 8 and 9 are new; 7 and 8 went away before the save, 9 while it ran.
  std::vector<Edit> edits{edit(8, Add), edit(7, Color), edit(9, Add), edit(8, Remove), edit(7, Remove), edit(9, Remove)};
  check("one of the saved edits stays", forgetRemoved(edits, 5) == 1);
  check("the removal made during the save can be undone",
        edits.size() == 2 && edits[0].id == 9 && edits[0].change == Add && edits[1].id == 9 && edits[1].change == Remove);
  std::vector<Edit> plain{edit(1, Add), edit(1, Color)};
  check("nothing removed, nothing forgotten", forgetRemoved(plain, 2) == 2 && plain.size() == 2);
  return failures == 0 ? 0 : 1;
}
