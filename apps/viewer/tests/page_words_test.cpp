#include "page_words.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace viewer;

namespace {
  void check(bool ok, const char* what, int line) {
    if (!ok) {
      std::fprintf(stderr, "line %d: %s\n", line, what);
      std::exit(1);
    }
  }
#define CHECK(x) check((x), #x, __LINE__)

  const annot::Look kPlain{.size = 10.0F, .rgb = 0, .font = 7, .family = "Serif"};

  // "one two" on the first line and "three" on the second, 5 points to a letter.
  PageWords words() {
    PageWords out({{.text = "one two three", .look = kPlain}}, WordAlign::Left);
    WordPlaces places{.box = {0.0F, 0.0F, 40.0F, 24.0F}, .touched = {}};
    for (std::size_t i = 0; i <= 13; ++i) {
      const bool second = i >= 8;
      const float x = 5.0F * static_cast<float>(second ? i - 8 : i);
      const float y = second ? 22.0F : 10.0F;
      places.stops.push_back({.at = i, .foot = {x, y}, .head = {x, y - 9.0F}});
    }
    out.setPlaces(places);
    return out;
  }
} // namespace

int main() {
  {
    PageWords w = words();
    w.moveTo({16.0F, 5.0F}, false);
    CHECK(w.caret() == 3);
    w.insert("s");
    CHECK(w.text() == "ones two three");
    w.insert("!");
    CHECK(w.changed());
    CHECK(w.undo()); // letters typed in a row go together
    CHECK(w.text() == "one two three");
    CHECK(!w.undo());
    CHECK(w.redo());
    CHECK(w.text() == "ones! two three");
  }
  {
    PageWords w = words();
    w.move(false, PageWords::Step::All, false);
    CHECK(w.caret() == 13);
    w.move(true, PageWords::Step::Word, false);
    CHECK(w.caret() == 8);
    w.move(true, PageWords::Step::Word, true);
    CHECK(w.selectedText() == "two ");
    w.erase(true, PageWords::Step::Letter);
    CHECK(w.text() == "one three");
  }
  {
    PageWords w = words();
    w.moveTo({11.0F, 5.0F}, false);
    w.moveLine(false, false);
    CHECK(w.caret() == 10);
    w.moveLine(false, false); // past the last line is its end
    CHECK(w.caret() == 13);
    w.move(true, PageWords::Step::Line, false);
    CHECK(w.caret() == 8);
    w.selectAll();
    CHECK(w.selection().size() == 2);
    w.moveTo({6.0F, 20.0F}, false);
    w.selectWord();
    CHECK(w.selectedText() == "three");
  }
  {
    // A sign over a letter goes with it, and by itself backwards.
    PageWords w({{.text = "कि", .look = kPlain}}, WordAlign::Left);
    w.erase(false, PageWords::Step::Letter);
    CHECK(w.text().empty());
    CHECK(w.look() == kPlain);
    CHECK(w.undo());
    w.move(false, PageWords::Step::All, false);
    w.erase(true, PageWords::Step::Letter);
    CHECK(w.text() == "क");
  }
  {
    // A look for the selection alone, in pieces.
    PageWords w = words();
    w.moveTo({1.0F, 5.0F}, false);
    w.selectWord();
    w.restyle([](annot::Look& look, bool&) { look.bold = true; });
    const auto all = w.pieces();
    CHECK(all.size() == 2 && all[0].text == "one" && all[0].look.bold && !all[1].look.bold);
    CHECK(w.look().bold);
    CHECK(w.undo() && w.pieces().size() == 1);
  }
  {
    // What an input method shows is no change until it is taken.
    PageWords w = words();
    w.moveTo({0.0F, 5.0F}, false);
    w.preview("ka");
    CHECK(w.text() == "kaone two three" && w.previewing());
    w.preview("");
    CHECK(w.text() == "one two three" && !w.changed());
    w.preview("ka");
    w.insert("क");
    CHECK(w.text() == "कone two three");
  }
  {
    // Right to left: the arrow goes the way it points.
    PageWords w({{.text = "ab", .look = kPlain}}, WordAlign::Right);
    w.setPlaces({.box = {}, .touched = {}, .stops = {{.at = 0, .foot = {20.0F, 10.0F}, .head = {20.0F, 1.0F}},
                                      {.at = 1, .foot = {15.0F, 10.0F}, .head = {15.0F, 1.0F}},
                                      {.at = 2, .foot = {10.0F, 10.0F}, .head = {10.0F, 1.0F}}}});
    w.move(true, PageWords::Step::Letter, false);
    CHECK(w.caret() == 1);
    w.move(false, PageWords::Step::Letter, false);
    CHECK(w.caret() == 0);
  }
  {
    std::vector<std::uint8_t> bytes(8 * 4 + 8 + 20);
    const std::uint32_t one = 1;
    std::memcpy(bytes.data() + 36, &one, 4);
    std::span<const std::uint8_t> all(bytes);
    CHECK(readPlaces(all) && all.empty());
    std::span<const std::uint8_t> cut(bytes.data(), bytes.size() - 1);
    CHECK(!readPlaces(cut));
  }
  return 0;
}
