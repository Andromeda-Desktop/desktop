#include "widgets/widget_grid.h"
#include "tests/test_check.h"
#include "tests/test_main.h"

#include <cmath>
#include <string>
#include <vector>

namespace {

  using desktop_widgets::GridItem;
  using desktop_widgets::GridPlace;
  using desktop_widgets::GridSpan;
  using desktop_widgets::GridSpec;
  using desktop_widgets::WidgetBox;
  using desktop_widgets::WidgetSize;

  GridSpec makeGrid(int columns, int rows, float scale) {
    const float width = static_cast<float>(columns * 176 - 16) * scale + 48.0F;
    const float height = static_cast<float>(rows * 176 - 16) * scale + 48.0F;
    return desktop_widgets::gridFor(width, height, 24.0F, scale);
  }

  void checkGeometry() {
    const GridSpec spec = desktop_widgets::gridFor(1000.0F, 600.0F, 24.0F, 1.0F);
    TEST_CHECK(spec.columns == 5 && spec.rows == 3);
    TEST_CHECK(spec.originX == 68.0F && spec.originY == 44.0F);
    const WidgetBox large = desktop_widgets::boxOf(spec, {1, 1, 0}, WidgetSize::Large);
    TEST_CHECK(large.x == 244.0F && large.y == 220.0F && large.width == 336.0F && large.height == 336.0F);
    const WidgetBox mini = desktop_widgets::boxOf(spec, {0, 0, 3}, WidgetSize::Mini);
    TEST_CHECK(mini.x == 156.0F && mini.y == 132.0F && mini.width == 72.0F && mini.height == 72.0F);
    const WidgetBox scaled = desktop_widgets::boxOf(makeGrid(2, 1, 1.5F), {0, 0, 0}, WidgetSize::Medium);
    TEST_CHECK(scaled.width == 504.0F && scaled.height == 240.0F);

    const GridSpec tiny = desktop_widgets::gridFor(10.0F, 10.0F, 24.0F, 2.0F);
    TEST_CHECK(tiny.columns == 1 && tiny.rows == 1);
    TEST_CHECK(!desktop_widgets::placeAt(tiny, 0.0F, 0.0F, WidgetSize::Medium));

    TEST_CHECK((desktop_widgets::placeAt(spec, -500.0F, 9000.0F, WidgetSize::Small) == GridPlace{0, 2, 0}));
    TEST_CHECK((desktop_widgets::placeAt(spec, 9000.0F, -500.0F, WidgetSize::Large) == GridPlace{3, 0, 0}));
  }

  void checkSpans() {
    const GridSpec spec = makeGrid(6, 3, 1.0F);
    const WidgetBox wide = desktop_widgets::boxOf(spec, {1, 0, 0}, {3, 2});
    TEST_CHECK(wide.x == 200.0F && wide.y == 24.0F && wide.width == 512.0F && wide.height == 336.0F);
    TEST_CHECK(desktop_widgets::namedSize({1, 1}) == WidgetSize::Small);
    TEST_CHECK(desktop_widgets::namedSize({2, 1}) == WidgetSize::Medium);
    TEST_CHECK(desktop_widgets::namedSize({2, 2}) == WidgetSize::Large);
    TEST_CHECK(desktop_widgets::namedSize(WidgetSize::Mini) == WidgetSize::Mini);
    TEST_CHECK(!desktop_widgets::namedSize({3, 1}));
    // A footprint takes every cell it covers.
    const std::vector<GridItem> items{{"clock", {4, 2}, {0, 0, 0}}};
    TEST_CHECK(!desktop_widgets::fits(spec, items, {"small", WidgetSize::Small, {3, 1, 0}}));
    TEST_CHECK(desktop_widgets::fits(spec, items, {"small", WidgetSize::Small, {4, 1, 0}}));
    TEST_CHECK((desktop_widgets::placeAt(spec, 9000.0F, 9000.0F, {4, 2}) == GridPlace{2, 1, 0}));
  }

  void checkFree() {
    const GridSpec spec = makeGrid(6, 4, 1.0F);
    const GridSpan clock = GridSpan::freely(410.0F, 250.0F);
    TEST_CHECK(clock.fine && clock.columns == 52 && clock.rows == 32);
    TEST_CHECK(!desktop_widgets::namedSize(clock));
    // It stands within half a step of the wanted middle.
    for (float x = 260.0F; x < 800.0F; x += 7.0F) {
      const auto place = desktop_widgets::placeAt(spec, x, 200.0F, clock);
      TEST_CHECK(place.has_value());
      const WidgetBox box = desktop_widgets::boxOf(spec, *place, clock);
      const float off = std::abs(box.x + box.width / 2.0F - x);
      const float middle = spec.originX + (6.0F * 176.0F - 16.0F) / 2.0F;
      TEST_CHECK(off <= 4.0F || (box.x + box.width / 2.0F == middle && off <= 12.0F));
    }
    // It reaches the margin round the cells and stays one step inside the screen.
    const WidgetBox corner = desktop_widgets::boxOf(spec, *desktop_widgets::placeAt(spec, 0.0F, 0.0F, clock), clock);
    TEST_CHECK(corner.x < spec.originX && corner.x >= 8.0F && corner.y < spec.originY && corner.y >= 8.0F);
    // Only a real overlap keeps it from a place.
    const std::vector<GridItem> small{{"small", WidgetSize::Small, {0, 0, 0}}};
    TEST_CHECK(desktop_widgets::fits(spec, small, {"clock", clock, {20, 0, 0}}));
    TEST_CHECK(!desktop_widgets::fits(spec, small, {"clock", clock, {19, 0, 0}}));
  }

  void checkQuarters() {
    const GridSpec spec = makeGrid(1, 1, 1.0F);
    std::vector<GridItem> items;
    for (int quarter = 0; quarter < 4; ++quarter) {
      const GridItem mini{std::to_string(quarter), WidgetSize::Mini, {0, 0, quarter}};
      TEST_CHECK(desktop_widgets::fits(spec, items, mini));
      items.push_back(mini);
      TEST_CHECK(!desktop_widgets::fits(spec, items, {"small", WidgetSize::Small, {0, 0, 0}}));
    }
    TEST_CHECK(!desktop_widgets::fits(spec, items, {"extra", WidgetSize::Mini, {0, 0, 2}}));
    TEST_CHECK(!desktop_widgets::fits(spec, {}, {"extra", WidgetSize::Mini, {0, 0, 4}}));
  }

} // namespace

TEST_MAIN(widget_grid) {
  checkGeometry();
  checkSpans();
  checkFree();
  checkQuarters();
  return 0;
}
