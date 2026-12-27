#include "flowing_text.h"

#include <array>
#include <bit>
#include <cstdio>
#include <cstdlib>

using namespace viewer;
using namespace viewer::flowing;

namespace {
  void check(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "failed: %s\n", what);
      std::exit(1);
    }
  }

  struct Bytes {
    std::vector<std::uint8_t> all;
    void put(std::uint32_t v) {
      const auto raw = std::bit_cast<std::array<std::uint8_t, 4>>(v);
      all.insert(all.end(), raw.begin(), raw.end());
    }
    void put(float v) { put(std::bit_cast<std::uint32_t>(v)); }
    // Words of one row, 10 points high, each as wide as its bytes; the first is bold.
    void block(std::uint32_t kind, const std::string& text, float y) {
      put(kind);
      put(0U);
      for (const float v : {0.0F, y, static_cast<float>(text.size()), y + 10.0F}) {
        put(v);
      }
      std::vector<std::pair<std::uint32_t, std::uint32_t>> words;
      for (std::uint32_t at = 0; at < text.size();) {
        const auto end = static_cast<std::uint32_t>(std::min(text.find(' ', at), text.size()));
        words.emplace_back(at, end);
        at = end + 1;
      }
      put(static_cast<std::uint32_t>(text.size()));
      put(static_cast<std::uint32_t>(words.size()));
      put(words.empty() ? 0U : 1U);
      all.insert(all.end(), text.begin(), text.end());
      for (const auto& [start, end] : words) {
        put(start);
        put(end);
        for (const float v : {static_cast<float>(start), y, static_cast<float>(end), y + 10.0F}) {
          put(v);
        }
      }
      if (!words.empty()) {
        put(0U);
        put(words.front().second);
        put(1U);
      }
    }
  };
} // namespace

int main() {
  Bytes one;
  one.block(5, "The reading room", 10.0F);
  one.block(1, "\u2022 Children get a card of their own when they", 30.0F);
  one.block(2, "1 Until six.", 90.0F);
  auto page = read(one.all, 3, 0);
  check(page && page->size() == 3, "three blocks");
  check((*page)[0].kind == Kind::Heading && (*page)[0].level == 1, "a heading");
  check((*page)[1].kind == Kind::Item && signOf((*page)[1]) == 4, "an item and its sign");
  check((*page)[1].words.size() == 10 && (*page)[1].spans.size() == 1 && (*page)[1].spans[0].bold, "words and spans");
  for (std::size_t cut = 0; cut < one.all.size(); ++cut) {
    check(!read(std::span(one.all).first(cut), 3, 0), "no block of bytes that are cut off");
  }

  Bytes two;
  two.block(0, "are six, not before.", 10.0F);
  two.block(0, "Films go home for a week.", 30.0F);
  auto next = read(two.all, 2, 1);
  check(join(*page, *next) && next->size() == 1, "a sentence that turns the page is one");
  const Block& item = (*page)[1];
  check(item.text == "\u2022 Children get a card of their own when they are six, not before.", item.text.c_str());
  check(item.words.back().page == 1 && item.text.substr(item.words.back().start) == "before.", "its words keep their page");
  check(!join(*page, *next), "a new sentence does not");

  // As the search gives it: "card" on the first page.
  const auto hit = touched(item, 0, {18.0F, 30.0F, 22.0F, 40.0F}, "CARD");
  check(hit && item.text.substr(hit->first, hit->second - hit->first) == "card", "a word that is searched for");
  const auto part = touched(item, 0, {18.0F, 30.0F, 22.0F, 40.0F}, "ar");
  check(part && part->second - part->first == 2, "a part of a word");
  check(!touched(item, 1, {18.0F, 30.0F, 22.0F, 40.0F}), "not on another line of another page");

  check(wordAt("(see here)", 2) == std::pair<std::size_t, std::size_t>{1, 4}, "a word without its bracket");
  check(wordAt("one  two", 4) == std::pair<std::size_t, std::size_t>{4, 4}, "nothing between two words");
  check(stops("a\u0928b", 0, 5) == std::vector<std::size_t>{0, 1, 4, 5}, "between letters, not bytes");
  check(rightToLeft("12 \u0627\u0644") && !rightToLeft("Nepal \u0627") && !rightToLeft("\u0928\u0947"), "which way it runs");
  return 0;
}
