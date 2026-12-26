#include "page_order.h"

#include <cstdio>
#include <cstdlib>

using namespace viewer;

namespace {
  void check(bool ok, const char* what) {
    if (!ok) {
      std::fprintf(stderr, "failed: %s\n", what);
      std::exit(1);
    }
  }
} // namespace

int main() {
  check(movedTo(5, {3}, 1) == Order{0, 3, 1, 2, 4}, "one page goes up");
  check(movedTo(5, {0}, 3) == Order{1, 2, 0, 3, 4}, "one page goes down, before the page it was dropped at");
  check(movedTo(5, {0, 4}, 2) == Order{1, 0, 4, 2, 3}, "pages from two places come together in their order");
  check(movedTo(5, {1, 2}, 2) == Order{0, 1, 2, 3, 4}, "a drop on itself changes nothing");
  check(movedTo(3, {0}, 9) == Order{1, 2, 0}, "past the end is the end");
  check(without(4, {1, 3}) == Order{0, 2}, "taken out");
  check(without(2, {0, 1}).empty(), "all of them");
  check(doubled(4, {0, 2}) == Order{0, 1, 2, 0, 2, 3}, "twice, after the last of them");
  using Ranges = std::vector<viewer::PageRange>;
  check(viewer::splitEvery(5, 2) == Ranges{{0, 2}, {2, 4}, {4, 5}} && viewer::splitEvery(3, 9) == Ranges{{0, 3}} && viewer::splitEvery(3, 0).empty(),
        "every few pages");
  check(viewer::splitAt(6, {4, 2, 4}) == Ranges{{0, 2}, {2, 4}, {4, 6}} && viewer::splitAt(6, {0, 9, 5}) == Ranges{{0, 5}, {5, 6}} &&
            viewer::splitAt(2, {}) == Ranges{{0, 2}},
        "a file from each of these pages");

  // Three cells of 100 with 20 between them in 400: 30 are left at each side.
  const GridPlan plan = GridPlan::of(7, 400.0F, 100.0F, 140.0F, 20.0F, 30.0F);
  check(plan.columns == 3 && plan.left == 30.0F && plan.rows() == 3 && plan.height() == 510.0F, "the plan");
  check(plan.x(4) == 150.0F && plan.y(4) == 170.0F, "a cell's place");
  check(plan.pageAt(150.0F, 170.0F) == 4U && !plan.pageAt(140.0F, 170.0F) && !plan.pageAt(150.0F, 160.0F) &&
            !plan.pageAt(160.0F, 350.0F) && !plan.pageAt(395.0F, 10.0F), "a point in a cell, between cells and past the last one");
  check(plan.gapAt(40.0F, 10.0F) == 0U && plan.gapAt(120.0F, 10.0F) == 1U && plan.gapAt(399.0F, 10.0F) == 3U &&
            plan.gapAt(0.0F, 200.0F) == 3U && plan.gapAt(399.0F, 900.0F) == 7U && plan.gapAt(-50.0F, -50.0F) == 0U, "gaps");
  check(plan.rowsIn(0.0F, 169.0F) == std::pair<std::size_t, std::size_t>{0, 0} &&
            plan.rowsIn(170.0F, 5000.0F) == std::pair<std::size_t, std::size_t>{1, 2}, "rows in view");
  check(GridPlan::of(3, 50.0F, 100.0F, 140.0F, 20.0F, 30.0F).columns == 1, "never without a column");
  const GridPlan one = GridPlan::of(3, 100.0F, 100.0F, 140.0F, 20.0F, 30.0F);
  check(one.gapAt(50.0F, 60.0F) == 0U && one.gapAt(50.0F, 80.0F) == 1U && one.gapAt(50.0F, 500.0F) == 3U, "one column");
  return 0;
}
