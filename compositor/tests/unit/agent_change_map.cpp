#include "agent/change_map.h"

#include "check.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

using andromeda::agent::ChangeMap;
using andromeda::agent::Changes;
using andromeda::agent::Rect;

namespace {

  bool covers(const std::vector<Rect>& rects, int x, int y) {
    return std::ranges::any_of(rects, [x, y](const Rect& r) {
      return x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height;
    });
  }

  ANDROMEDA_TEST(aSmallChangeStaysSmall) {
    ChangeMap map;
    map.resize(1920, 1080);
    const std::uint64_t seen = map.rev();
    CHECK(map.since(0).whole);
    CHECK(map.since(seen).rects.empty());
    map.mark({.x = 100, .y = 100, .width = 2, .height = 18});
    const Changes changes = map.since(seen);
    CHECK(!changes.whole);
    CHECK_EQ(changes.rects.size(), std::size_t{1});
    CHECK(changes.rects.front() == (Rect{.x = 96, .y = 96, .width = 32, .height = 32}));
    CHECK(map.since(changes.rev).rects.empty());
  }

  ANDROMEDA_TEST(aNewSizeAsksForTheWholeWindow) {
    ChangeMap map;
    map.resize(640, 480);
    const std::uint64_t seen = map.rev();
    map.resize(640, 480);
    CHECK_EQ(map.rev(), seen);
    map.resize(641, 480);
    const Changes changes = map.since(seen);
    CHECK(changes.whole);
    CHECK(changes.rects.front() == (Rect{.x = 0, .y = 0, .width = 641, .height = 480}));
  }

  // Random windows, changes and readers against a model that keeps the revision of every pixel.
  ANDROMEDA_TEST(everyChangeIsCovered) {
    std::mt19937 random(7);
    const auto pick = [&random](int low, int high) { return std::uniform_int_distribution(low, high)(random); };
    for (int run = 0; run < 60; ++run) {
      const int width = pick(1, 300);
      const int height = pick(1, 300);
      ChangeMap map;
      map.resize(width, height);
      std::vector<std::uint64_t> pixels(static_cast<std::size_t>(width * height), map.rev());
      std::vector<std::uint64_t> readers{map.rev()};
      const int marks = pick(1, 40);
      for (int i = 0; i < marks; ++i) {
        const Rect area{.x = pick(-40, 320), .y = pick(-40, 320), .width = pick(0, 50), .height = pick(0, 50)};
        const std::uint64_t before = map.rev();
        map.mark(area);
        bool inside = false;
        for (int y = std::max(area.y, 0); y < std::min(area.y + area.height, height); ++y) {
          for (int x = std::max(area.x, 0); x < std::min(area.x + area.width, width); ++x) {
            pixels[static_cast<std::size_t>(y * width + x)] = map.rev();
            inside = true;
          }
        }
        CHECK_EQ(map.rev() != before, inside);
        readers.push_back(map.rev());
      }
      for (const std::uint64_t seen : readers) {
        const Changes changes = map.since(seen);
        CHECK(changes.rects.size() <= ChangeMap::kMaxRects);
        CHECK_EQ(changes.rects.empty(), seen == map.rev());
        for (const Rect& r : changes.rects) {
          CHECK(r.x >= 0 && r.y >= 0 && r.width > 0 && r.height > 0);
          CHECK(r.x + r.width <= width && r.y + r.height <= height);
        }
        bool missed = false;
        for (int y = 0; y < height; ++y) {
          for (int x = 0; x < width; ++x) {
            missed |= pixels[static_cast<std::size_t>(y * width + x)] > seen && !covers(changes.rects, x, y);
          }
        }
        CHECK(!missed);
      }
    }
  }

} // namespace

int main() { return RUN_TESTS(); }
