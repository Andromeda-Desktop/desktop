// Joining and selecting the text of a picture, through the public functions.
#include "dbus/picture_text/picture_text.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace picture_text;

namespace {
  int gFailed = 0;

#define CHECK(condition)                                                                                               \
  do {                                                                                                                 \
    if (!(condition)) {                                                                                                \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                                        \
      ++gFailed;                                                                                                       \
    }                                                                                                                  \
  } while (false)

  Quad box(float x, float y, float w, float h = 20.0F) {
    return {Point{x, y}, Point{x + w, y}, Point{x + w, y + h}, Point{x, y + h}};
  }

  // Words 10 px a byte, a space between them.
  Line line(std::uint32_t block, float x, float y, const std::string& text) {
    Line out{.number = 0, .block = block, .quad = box(x, y, 10.0F * static_cast<float>(text.size())), .text = text,
             .words = {}, .confidence = 1.0};
    std::size_t start = 0;
    while (start < text.size()) {
      std::size_t end = text.find(' ', start);
      end = end == std::string::npos ? text.size() : end;
      out.words.push_back({.start = static_cast<std::uint32_t>(start), .end = static_cast<std::uint32_t>(end),
                           .quad = box(x + 10.0F * static_cast<float>(start), y, 10.0F * static_cast<float>(end - start))});
      start = end + 1;
    }
    return out;
  }

  std::vector<Line> menu() {
    return {line(0, 0, 0, "Winter menu"),          line(1, 0, 40, "Pumpkin soup"), line(2, 400, 41, "6,50"),
            line(1, 0, 70, "Mushroom risotto"), line(2, 400, 70, "12,00")};
  }

  void joinsColumnsBlocksAndLines() {
    CHECK(joined(menu(), true) == "Winter menu\n\nPumpkin soup\t6,50\n\nMushroom risotto\t12,00");
    const std::vector<Line> prose{line(0, 0, 0, "The quick"), line(0, 0, 30, "brown fox"), line(1, 0, 90, "Next")};
    CHECK(joined(prose, true) == "The quick\nbrown fox\n\nNext");
    CHECK(joined(prose, false) == "The quick brown fox\n\nNext");
    std::vector<Quad> places;
    for (const Line& each : menu()) {
      places.push_back(each.quad);
    }
    CHECK(rows(places) == 3);
    CHECK(rows({}) == 0);
  }

  void joinsHyphenatedWordsOnlyWithoutBreaks() {
    const std::vector<Line> split{line(0, 0, 0, "an exam-"), line(0, 0, 30, "ple of")};
    CHECK(joined(split, false) == "an example of");
    CHECK(joined(split, true) == "an exam-\nple of");
    const std::vector<Line> range{line(0, 0, 0, "pages 10-"), line(0, 0, 30, "12")};
    CHECK(joined(range, false) == "pages 10- 12");
    const std::vector<Line> dash{line(0, 0, 0, "wait -"), line(0, 0, 30, "here")};
    CHECK(joined(dash, false) == "wait - here");
    const std::vector<Line> umlaut{line(0, 0, 0, "Ge\xc3\xa4-"), line(0, 0, 30, "\xc3\xa4nderung")};
    CHECK(joined(umlaut, false) == "Ge\xc3\xa4\xc3\xa4nderung");
  }

  void joinsChineseWithoutASpace() {
    const std::vector<Line> chinese{line(0, 0, 0, "\xe4\xb8\xad\xe6\x96\x87"), line(0, 0, 30, "\xe6\x97\xa5")};
    CHECK(joined(chinese, false) == "\xe4\xb8\xad\xe6\x96\x87\xe6\x97\xa5");
    const std::vector<Line> mixed{line(0, 0, 0, "\xe4\xb8\xad"), line(0, 0, 30, "USB")};
    CHECK(joined(mixed, false) == "\xe4\xb8\xad USB");
  }

  void skipsLinesWithoutText() {
    std::vector<Line> lines{line(0, 0, 0, "one"), line(0, 0, 30, ""), line(0, 0, 60, "two")};
    CHECK(joined(lines, true) == "one\ntwo");
    CHECK(joined(std::vector<Line>{}, true).empty());
  }

  // A line turned by 10 degrees still has its price on its row, and the next line does not.
  void findsTheRowOfATurnedLine() {
    constexpr float kSin = 0.17365F;
    constexpr float kCos = 0.98481F;
    const auto turned = [&](float x, float y) { return Point{x * kCos - y * kSin, x * kSin + y * kCos}; };
    const auto turnedLine = [&](float x, float y, const std::string& text) {
      Line out{.number = 0, .block = 0, .quad = {turned(x, y), turned(x + 80, y), turned(x + 80, y + 20), turned(x, y + 20)},
               .text = text, .words = {}, .confidence = 1.0};
      return out;
    };
    const std::vector<Line> lines{turnedLine(0, 0, "Soup"), turnedLine(400, 0, "6"), turnedLine(0, 30, "Cake")};
    CHECK(joined(lines, true) == "Soup\t6\nCake");
  }

  void hitsWords() {
    const auto lines = menu();
    CHECK((wordAt(lines, {85, 10}) == Position{0, 1}));
    CHECK(!wordAt(lines, {65, 10}));  // the space between two words
    CHECK(!wordAt(lines, {300, 200}));
    CHECK((wordNear(lines, {65, 10}) == Position{0, 0}));
    CHECK((wordNear(lines, {900, 72}) == Position{4, 0}));
    CHECK(!wordNear(std::vector<Line>{}, {0, 0}));
  }

  void selectsRanges() {
    const auto lines = menu();
    const Range range = between(lines, {3, 0}, {1, 1}, Unit::Word);
    CHECK((range == Range{{1, 1}, {3, 0}}));
    CHECK(textOf(lines, range, true) == "soup\t6,50\n\nMushroom");
    const auto marks = outlines(lines, range);
    CHECK(marks.size() == 3);
    CHECK(marks.size() == 3 && marks[0][0].x == 80 && marks[0][1].x == 120 && marks[0][2].y == 60);
    CHECK(marks.size() == 3 && marks[2][0].x == 0 && marks[2][1].x == 80);
    const Range whole = between(lines, {1, 1}, {1, 0}, Unit::Line);
    CHECK(textOf(lines, whole, true) == "Pumpkin soup");
    CHECK(textOf(lines, between(lines, {0, 0}, {0, 0}, Unit::Word), true) == "Winter");
  }

  void selectsEverything() {
    std::vector<Line> lines = menu();
    lines.insert(lines.begin(), line(0, 0, -30, ""));
    lines.push_back(line(3, 0, 200, ""));
    const auto all = everything(lines);
    CHECK((all && all->first == Position{1, 0} && all->last == Position{5, 0}));
    CHECK(all && textOf(lines, *all, true) == joined(menu(), true));
    CHECK(!everything(std::vector<Line>{}));
  }

  void cutsLinesToABox() {
    const auto lines = menu();
    // The middle of "Pumpkin" (0 to 70) is left of the box, that of "soup" (80 to 120) is in it.
    const auto cut = within(lines, {.left = 50, .top = 35, .right = 430, .bottom = 65});
    CHECK(joined(cut, true) == "soup\t6,50");
    CHECK(cut.size() == 2 && cut[0].quad[0].x == 80 && cut[0].quad[1].x == 120);
    CHECK(joined(within(lines, {.left = -10, .top = -10, .right = 900, .bottom = 900}), true) == joined(lines, true));
    CHECK(within(lines, {.left = 200, .top = 0, .right = 300, .bottom = 900}).empty());
    CHECK(touches(lines[1].quad, {.left = 110, .top = 50, .right = 200, .bottom = 55}));
    CHECK(!touches(lines[1].quad, {.left = 120, .top = 50, .right = 200, .bottom = 55}));
  }

  void cutsAnOutlineToABox() {
    const Quad quad = box(0, 40, 120);
    const auto part = cut(quad, {.left = 30, .top = 45, .right = 60, .bottom = 90});
    CHECK((part && *part == box(30, 40, 30)));
    CHECK(cut(quad, {.left = -10, .top = 0, .right = 900, .bottom = 90}) == quad);
    CHECK(!cut(quad, {.left = 0, .top = 55, .right = 900, .bottom = 90})); // the middle line is above
    CHECK(!cut(quad, {.left = 120, .top = 0, .right = 900, .bottom = 90}));
  }

  void findsTheBlockUnderAPoint() {
    const auto lines = menu();
    CHECK(blockAt(lines, {65, 50}) == 1U); // the space between two words
    CHECK(blockAt(lines, {410, 50}) == 2U);
    CHECK(!blockAt(lines, {300, 50}));
  }
} // namespace

int main() {
  joinsColumnsBlocksAndLines();
  joinsHyphenatedWordsOnlyWithoutBreaks();
  joinsChineseWithoutASpace();
  skipsLinesWithoutText();
  findsTheRowOfATurnedLine();
  hitsWords();
  selectsRanges();
  selectsEverything();
  cutsLinesToABox();
  cutsAnOutlineToABox();
  findsTheBlockUnderAPoint();
  if (gFailed != 0) {
    return 1;
  }
  std::puts("picture_text_test: ok");
  return 0;
}
