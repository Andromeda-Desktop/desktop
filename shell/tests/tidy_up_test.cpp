#include "shell/desktop_layer/edit/tidy_up.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <print>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace {

  using desktop_edit::SubjectMask;
  using desktop_widgets::GridItem;
  using desktop_widgets::GridPlace;
  using desktop_widgets::GridSpan;
  using desktop_widgets::LayoutScreen;
  using desktop_widgets::WidgetBox;
  using desktop_widgets::WidgetSize;

  LayoutScreen makeScreen(const std::string& key, int cols, int rows, float scale = 1.0F, float bar = 32.0F) {
    const float width = static_cast<float>(cols * 176 - 16) * scale + 48.0F * scale;
    const float height = static_cast<float>(rows * 176 - 16) * scale + 48.0F * scale + bar;
    return {key, width, height, 0.0F, bar, desktop_widgets::gridFor(width, height - bar, 24.0F * scale, scale)};
  }

  bool overlaps(const WidgetBox& a, const WidgetBox& b) {
    return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height;
  }

  bool touchesSubject(const LayoutScreen& screen, const GridItem& item, const SubjectMask& subject) {
    if (subject.empty()) {
      return false;
    }
    const WidgetBox box = desktop_widgets::boxOf(screen.grid, item.place, item.size);
    const float x0 = box.x + screen.usableX;
    const float y0 = box.y + screen.usableY;
    const float x1 = x0 + box.width;
    const float y1 = y0 + box.height;
    const float sx = static_cast<float>(subject.width) / screen.width;
    const float sy = static_cast<float>(subject.height) / screen.height;
    const int left = std::clamp(static_cast<int>(std::floor(x0 * sx)), 0, subject.width - 1);
    const int right = std::clamp(static_cast<int>(std::ceil(x1 * sx)), left + 1, subject.width);
    const int top = std::clamp(static_cast<int>(std::floor(y0 * sy)), 0, subject.height - 1);
    const int bottom = std::clamp(static_cast<int>(std::ceil(y1 * sy)), top + 1, subject.height);
    for (int y = top; y < bottom; ++y) {
      for (int x = left; x < right; ++x) {
        if (subject.alpha[static_cast<std::size_t>(y * subject.width + x)] >= desktop_edit::kSubjectThreshold) {
          return true;
        }
      }
    }
    return false;
  }

  void checkResultInvariants(
      const LayoutScreen& screen, const std::vector<GridItem>& input, const std::vector<GridItem>& output, unsigned seed
  ) {
    if (output.size() != input.size()) {
      std::println(stderr, "seed {}", seed);
      TEST_CHECK(output.size() == input.size());
    }
    std::set<std::string> seen;
    for (std::size_t i = 0; i < input.size(); ++i) {
      TEST_CHECK(output[i].id == input[i].id);
      TEST_CHECK(output[i].size == input[i].size);
      TEST_CHECK(seen.insert(output[i].id).second);
      const WidgetBox box = desktop_widgets::boxOf(screen.grid, output[i].place, output[i].size);
      const float right = screen.grid.originX + static_cast<float>(screen.grid.columns * 176 - 16) * screen.grid.scale;
      const float bottom = screen.grid.originY + static_cast<float>(screen.grid.rows * 176 - 16) * screen.grid.scale;
      if (output[i].size.columns <= screen.grid.columns && output[i].size.rows <= screen.grid.rows) {
        TEST_CHECK(box.x >= screen.grid.originX - 0.5F);
        TEST_CHECK(box.y >= screen.grid.originY - 0.5F);
        TEST_CHECK(box.x + box.width <= right + 0.5F);
        TEST_CHECK(box.y + box.height <= bottom + 0.5F);
      }
      for (std::size_t j = i + 1; j < output.size(); ++j) {
        TEST_CHECK(!overlaps(box, desktop_widgets::boxOf(screen.grid, output[j].place, output[j].size)));
      }
    }
  }

  void testAvoidsSubjectWhenRoomExists() {
    const LayoutScreen screen = makeScreen("DP-1", 4, 3);
    LumaGrid calm{.columns = 16, .rows = 12, .cells = std::vector<std::uint8_t>(192, 64)};
    SubjectMask subject{.width = 16, .height = 12, .alpha = std::vector<std::uint8_t>(192, 0)};
    // Mark the left half as subject.
    for (int y = 0; y < 12; ++y) {
      for (int x = 0; x < 8; ++x) {
        subject.alpha[static_cast<std::size_t>(y * 16 + x)] = 255;
      }
    }
    const std::vector<GridItem> items = {
        {"w1", WidgetSize::Small, {0, 0, 0}},
        {"w2", WidgetSize::Small, {0, 1, 0}},
        {"w3", WidgetSize::Medium, {0, 2, 0}},
    };
    const auto out = desktop_edit::tidyUp(items, screen, calm, &subject);
    checkResultInvariants(screen, items, out, 0);
    for (const GridItem& item : out) {
      TEST_CHECK(!touchesSubject(screen, item, subject));
    }
  }

  void testLargestFirstAndOrderKept() {
    // Only cell (0,0) and (2,0) are calm; the rest are noisy.
    const LayoutScreen screen = makeScreen("DP-1", 4, 1);
    LumaGrid luma{.columns = 4, .rows = 1, .cells = {10, 240, 10, 240}};
    // Give each column a sub-cell grid so spread is high everywhere except column 0.
    LumaGrid spread{.columns = 8, .rows = 2, .cells = std::vector<std::uint8_t>(16, 200)};
    for (int r = 0; r < 2; ++r) {
      for (int c = 0; c < 4; ++c) {
        spread.cells[static_cast<std::size_t>(r * 8 + c)] = 40;
      }
    }
    spread.cells[4] = 0;
    spread.cells[5] = 255;
    spread.cells[12] = 255;
    spread.cells[13] = 0;
    spread.cells[6] = 0;
    spread.cells[7] = 255;
    spread.cells[14] = 255;
    spread.cells[15] = 0;

    // Small widget listed before Medium widget; Medium MUST get the calm (0,0)-(1,0) span first.
    const std::vector<GridItem> items = {
        {"small-first", WidgetSize::Small, {3, 0, 0}},
        {"medium-second", WidgetSize::Medium, {2, 0, 0}},
    };
    const auto out = desktop_edit::tidyUp(items, screen, spread, nullptr);
    checkResultInvariants(screen, items, out, 0);
    TEST_CHECK((out[1].place == GridPlace{0, 0, 0}));
    TEST_CHECK((out[0].place != GridPlace{0, 0, 0}));

    // Two equal Small widgets both on the left side: first in input order wins the best calm cell (0,0).
    const std::vector<GridItem> equal = {
        {"first", WidgetSize::Small, {0, 0, 0}},
        {"second", WidgetSize::Small, {1, 0, 0}},
    };
    const auto eqOut = desktop_edit::tidyUp(equal, screen, spread, nullptr);
    checkResultInvariants(screen, equal, eqOut, 0);
    TEST_CHECK((eqOut[0].place == GridPlace{0, 0, 0}));
    TEST_CHECK((eqOut[1].place == GridPlace{1, 0, 0}));
    (void)luma;
  }

  void testFullGridAndUnfittable() {
    const LayoutScreen screen = makeScreen("DP-1", 2, 2);
    LumaGrid calm{.columns = 4, .rows = 4, .cells = std::vector<std::uint8_t>(16, 42)};
    const std::vector<GridItem> full = {
        {"a", WidgetSize::Small, {0, 0, 0}},
        {"b", WidgetSize::Small, {1, 0, 0}},
        {"c", WidgetSize::Small, {0, 1, 0}},
        {"d", WidgetSize::Small, {1, 1, 0}},
    };
    const auto out = desktop_edit::tidyUp(full, screen, calm, nullptr);
    checkResultInvariants(screen, full, out, 0);
    TEST_CHECK(out == desktop_edit::tidyUp(full, screen, calm, nullptr));

    // Tight 4x2 grid: Large in middle would strand two Mediums on either edge; nothing may overlap or vanish.
    const LayoutScreen tight = makeScreen("DP-1", 4, 2);
    LumaGrid busySides{.columns = 8, .rows = 4, .cells = std::vector<std::uint8_t>(32, 80)};
    for (int r = 0; r < 4; ++r) {
      busySides.cells[static_cast<std::size_t>(r * 8 + 0)] = 0;
      busySides.cells[static_cast<std::size_t>(r * 8 + 1)] = 255;
      busySides.cells[static_cast<std::size_t>(r * 8 + 6)] = 0;
      busySides.cells[static_cast<std::size_t>(r * 8 + 7)] = 255;
    }
    const std::vector<GridItem> packed = {
        {"large", WidgetSize::Large, {0, 0, 0}},
        {"med1", WidgetSize::Medium, {2, 0, 0}},
        {"med2", WidgetSize::Medium, {2, 1, 0}},
    };
    const auto packedOut = desktop_edit::tidyUp(packed, tight, busySides, nullptr);
    checkResultInvariants(tight, packed, packedOut, 0);

    // Oversized item stays where it is.
    const LayoutScreen small = makeScreen("DP-1", 1, 1);
    const std::vector<GridItem> oversize = {{"big", WidgetSize::Large, {0, 0, 0}}};
    const auto overOut = desktop_edit::tidyUp(oversize, small, calm, nullptr);
    TEST_CHECK(overOut.size() == 1 && overOut[0] == oversize[0]);
  }

  void testRandomLayoutsAndPictures() {
    constexpr std::array kSizes{WidgetSize::Mini, WidgetSize::Small, WidgetSize::Medium, WidgetSize::Large};
    for (unsigned seed = 1; seed <= 1000; ++seed) {
      std::mt19937 rng(seed);
      auto pick = [&](int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); };
      const int cols = 2 + pick(6);
      const int rows = 2 + pick(3);
      const float scale = (pick(2) == 0) ? 1.0F : 1.5F;
      const LayoutScreen screen = makeScreen("DP-1", cols, rows, scale);

      std::vector<GridItem> items;
      const int count = 1 + pick(10);
      for (int i = 0; i < count; ++i) {
        const GridSpan size = kSizes[static_cast<std::size_t>(pick(4))];
        if (const auto place = desktop_widgets::nearestFree(screen.grid, items, size, {pick(cols), pick(rows), 0})) {
          items.push_back({"w" + std::to_string(i), size, *place});
        }
      }

      LumaGrid luma{.columns = 16, .rows = 8, .cells = std::vector<std::uint8_t>(128)};
      for (std::uint8_t& c : luma.cells) {
        c = static_cast<std::uint8_t>(pick(256));
      }

      SubjectMask subject;
      const bool useSubject = (pick(2) == 0);
      if (useSubject) {
        subject = {.width = 16, .height = 8, .alpha = std::vector<std::uint8_t>(128, 0)};
        const int sx = pick(12);
        const int sy = pick(6);
        for (int y = sy; y < std::min(8, sy + 2); ++y) {
          for (int x = sx; x < std::min(16, sx + 4); ++x) {
            subject.alpha[static_cast<std::size_t>(y * 16 + x)] = 255;
          }
        }
      }

      const auto first = desktop_edit::tidyUp(items, screen, luma, useSubject ? &subject : nullptr);
      const auto second = desktop_edit::tidyUp(items, screen, luma, useSubject ? &subject : nullptr);
      TEST_CHECK(first == second);
      checkResultInvariants(screen, items, first, seed);
    }
  }

  void testEmptyAndMalformedInputs() {
    const LayoutScreen screen = makeScreen("DP-1", 4, 3);
    const LumaGrid emptyLuma;
    TEST_CHECK(desktop_edit::tidyUp({}, screen, emptyLuma, nullptr).empty());
    const std::vector<GridItem> items = {{"a", WidgetSize::Small, {0, 0, 0}}};
    const SubjectMask badMask{.width = 4, .height = 4, .alpha = {255, 255}};
    const auto out = desktop_edit::tidyUp(items, screen, emptyLuma, &badMask);
    checkResultInvariants(screen, items, out, 0);
  }

} // namespace

TEST_MAIN(tidy_up) {
  testAvoidsSubjectWhenRoomExists();
  testLargestFirstAndOrderKept();
  testFullGridAndUnfittable();
  testRandomLayoutsAndPictures();
  testEmptyAndMalformedInputs();
  std::println("tidy_up_test: ok");
  return 0;
}
