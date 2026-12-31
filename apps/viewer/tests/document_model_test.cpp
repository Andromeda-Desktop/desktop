#include "document_model.h"

#include <cmath>
#include <print>
#include <string>
#include <utility>

namespace {
  int g_failures = 0;

  void expect(bool ok, const std::string& what) {
    if (!ok) {
      std::println(stderr, "document_model_test: {}", what);
      ++g_failures;
    }
  }

  std::vector<viewer::RectF> hits(std::size_t n) { return std::vector<viewer::RectF>(n, viewer::RectF{1, 2, 3, 4}); }
} // namespace

int main() {
  using viewer::DocumentModel;
  using viewer::PageSize;
  using viewer::PageTurns;
  using viewer::RectF;
  using viewer::turned;

  // A drag that began on one page is measured on the page it has come to.
  {
    DocumentModel model;
    model.reset(4, 600.0F, 800.0F);
    model.setViewportWidth(1300.0F);
    model.setZoom(0.5F);
    const auto is = [&](DocumentModel::PagePoint from, std::size_t page, float x, float y) {
      const DocumentModel::PagePoint at = model.nearestPage(from);
      return at.page == page && std::abs(at.x - x) < 0.1F && std::abs(at.y - y) < 0.1F;
    };
    constexpr float kStep = 800.0F + DocumentModel::kPageGap / 0.5F; // from page to page, in points
    expect(is({0, 100.0F, 200.0F}, 0, 100.0F, 200.0F), "a point on its own page stays there");
    expect(is({0, 100.0F, kStep + 30.0F}, 1, 100.0F, 30.0F), "a drag down comes to the next page");
    expect(is({0, 100.0F, 3.0F * kStep + 30.0F}, 3, 100.0F, 30.0F), "a drag down comes to a page farther on");
    expect(is({2, 100.0F, 700.0F - 2.0F * kStep}, 0, 100.0F, 700.0F), "a drag up comes to a page before");
    expect(is({0, 100.0F, 805.0F}, 0, 100.0F, 805.0F), "the first half of the gap is still the page above");
    expect(is({0, 100.0F, -500.0F}, 0, 100.0F, -500.0F), "nothing stands above the first page");
    expect(is({3, 100.0F, 5000.0F}, 3, 100.0F, 5000.0F), "nothing stands below the last page");
    model.setSpreads(true); // 0, then 1 beside 2, then 3
    expect(is({1, 650.0F, 200.0F}, 2, 650.0F - 600.0F - DocumentModel::kSpreadGap / 0.5F, 200.0F), "a drag goes on in the page beside");
    expect(is({2, -50.0F, 200.0F}, 1, 550.0F + DocumentModel::kSpreadGap / 0.5F, 200.0F), "and back");
    expect(is({3, 100.0F, 5000.0F}, 3, 100.0F, 5000.0F), "a row of one page has none beside it");
  }

  // A zoom keeps the picture on screen, also in the middle of the one before it and at the end of the document.
  {
    DocumentModel model;
    model.reset(100, 600.0F, 800.0F);
    model.setViewportWidth(900.0F);
    model.setZoom(1.0F);
    constexpr float kView = 700.0F;
    const auto near = [](float a, float b) { return std::abs(a - b) < 0.1F; };
    for (const float start : {0.0F, 40000.0F, model.contentHeight() - kView}) {
      model.setZoom(1.0F);
      viewer::ColumnAxis axis{.scroll = start};
      float scale = 1.0F;
      for (const auto [factor, at] : {std::pair{1.1F, 500.0F}, std::pair{1.25F, 100.0F}, std::pair{0.6F, 650.0F}}) {
        const std::size_t page = model.pageAt(axis.pointAt(at, scale));
        const float before = model.pageBox(page).y0;
        const auto shown = [&](float point) {
          return axis.shift + (axis.origin - axis.scroll) + scale * (point - axis.origin);
        };
        const float top = shown(before);
        const float bottom = shown(model.pageBox(page).y1);
        model.zoomBy(factor);
        axis.relayout(before, model.pageBox(page).y0, factor, at, model.contentHeight() - kView, scale, 0.0F);
        scale /= factor;
        expect(near(shown(model.pageBox(page).y0), top) && near(shown(model.pageBox(page).y1), bottom),
               "the page stays where it is on screen when a zoom lays it out again");
        expect(axis.scroll >= 0.0F && axis.scroll <= model.contentHeight() - kView, "a zoom scrolls within the document");
        axis.grip(300.0F, scale);
        expect(near(shown(model.pageBox(page).y0), top), "a pinch that takes hold does not move the page");
        // Part of the way to rest, where the next zoom takes over.
        scale = 1.0F + (scale - 1.0F) * 0.4F;
        axis.shift *= 0.4F;
      }
    }
  }

  {
    DocumentModel model;
    model.reset(6, 600.0F, 800.0F);
    model.startSearch("latency", 3);
    for (std::size_t page = 0; page < 6; ++page) {
      model.setHits(page, hits(page == 0 || page == 3 || page == 5 ? 1 : 0));
      expect(model.selectInitialHit() == (page == 3), "page 4 is selected once, never page 1");
    }
    expect(model.hitCount() == 3 && model.currentOrdinal() == 2, "the count still includes all pages");
    model.startSearch("latency", 3, 20.0F);
    for (std::size_t page = 0; page < 6; ++page) {
      model.setHits(page, page == 3 ? std::vector<viewer::RectF>{{0, 2, 3, 4}, {0, 32, 3, 34}} : hits(0));
      model.selectInitialHit();
    }
    expect(model.currentOrdinal() == 2, "the first visible match wins on a partially visible page");
    model.startSearch("latency", 3);
    for (std::size_t page = 0; page < 6; ++page) {
      model.setHits(page, hits(page == 0 ? 1 : 0));
      expect(model.selectInitialHit() == (page == 5), "wrap only after the end of the scan");
    }
    expect(model.currentOrdinal() == 1, "a sole earlier match is not missed");
  }

  // Run again on a new version, a search takes the match nearest the old one, also the second of a line.
  {
    DocumentModel model;
    model.reset(3, 600.0F, 800.0F);
    model.startSearch("word", 1, 0.0F, RectF{300.0F, 100.0F, 340.0F, 112.0F});
    model.setHits(0, hits(1));
    expect(!model.selectInitialHit(), "an earlier page is not taken");
    model.setHits(1, {{72.0F, 100.0F, 112.0F, 112.0F}, {302.0F, 101.0F, 342.0F, 113.0F}, {72.0F, 400.0F, 112.0F, 412.0F}});
    expect(model.selectInitialHit() && model.currentOrdinal() == 3, "the match at the old place stays current");
  }

  // Search walks hits in page order, skips pages without hits and wraps at the end.
  {
    DocumentModel model;
    model.reset(4, 600.0F, 800.0F);
    model.startSearch("word");
    for (std::size_t page : {0UZ, 1UZ, 2UZ, 3UZ}) {
      expect(model.nextPageToScan() == page, "pages scan in order");
      model.setHits(page, hits(page == 1 ? 2 : page == 3 ? 1 : 0));
    }
    expect(model.searchDone() && model.hitCount() == 3, "three hits after the scan");
    expect(model.nextHit(0) && model.currentOrdinal() == 1 && model.currentHit()->page == 1, "first hit on page 2");
    expect(model.nextHit(0) && model.currentOrdinal() == 2, "second hit on the same page");
    expect(model.nextHit(0) && model.currentHit()->page == 3, "third hit on page 4");
    expect(model.nextHit(0) && model.currentOrdinal() == 1, "next after the last wraps to the first");
    expect(model.previousHit(0) && model.currentOrdinal() == 3, "previous before the first wraps to the last");
  }

  // The first hit starts at the page in view, not at page 1.
  {
    DocumentModel model;
    model.reset(3, 600.0F, 800.0F);
    model.startSearch("word");
    for (std::size_t page = 0; page < 3; ++page) {
      model.setHits(page, hits(1));
    }
    expect(model.nextHit(2) && model.currentHit()->page == 2, "next from the page in view");
  }

  // A reply for a page out of order (an older search) is ignored; no hits ends with none.
  {
    DocumentModel model;
    model.reset(2, 600.0F, 800.0F);
    model.startSearch("absent");
    model.setHits(1, hits(5));
    expect(model.hitCount() == 0, "out-of-order page ignored");
    model.setHits(0, {});
    model.setHits(1, {});
    expect(model.searchDone() && model.hitCount() == 0, "no hits ends the search");
    expect(!model.nextHit(0), "no hit to move to");
  }

  // Two pages side by side: the first alone, then pairs; a fit holds the pair, and a page of another size is centred.
  {
    DocumentModel model;
    model.reset(6, 500.0F, 1000.0F);
    model.setViewportWidth(1002.0F);
    model.setSpreads(true);
    using Row = std::pair<std::size_t, std::size_t>;
    expect(model.rowCount() == 4 && model.rowPages(0) == Row{0, 0} && model.rowPages(1) == Row{1, 2} && model.rowPages(3) == Row{5, 5},
           "the first page stands alone, the last one too when no partner is left");
    expect(model.zoom() == 1.0F && model.contentWidth() == 1002.0F, "fit width fits the pair and its gap");
    const auto left = model.pageBox(1);
    const auto right = model.pageBox(2);
    expect(left.x0 == 0.0F && right.x0 == 500.0F + DocumentModel::kSpreadGap && right.x1 == 1002.0F, "the pair stands side by side");
    expect(left.y0 == right.y0 && left.y0 == 1000.0F + DocumentModel::kPageGap, "in one row");
    expect(model.pageBox(0).x0 == 251.0F && model.pageBox(0).x1 == 751.0F, "a page alone stands in the middle");
    expect(model.pageAt(right.y0 + 5.0F) == 1 && model.visiblePages(left.y0, left.y0 + 10.0F) == Row{1, 2}, "a row shows both its pages");
    expect(model.stepRow(2, 1) == 3 && model.stepRow(2, -1) == 0 && model.stepRow(0, -1) == 0 && model.stepRow(5, 1) == 5,
           "a step goes one row on and stops at the ends");
    expect(model.contentHeight() == 4.0F * 1000.0F + 3.0F * DocumentModel::kPageGap, "four rows high");
    model.setPageSize(2, 400.0F, 600.0F);
    const auto small = model.pageBox(2);
    expect(small.y0 == left.y0 + 200.0F && small.y1 == left.y1 - 200.0F && small.x0 == model.pageBox(1).x1 + DocumentModel::kSpreadGap,
           "a smaller page stands beside the middle of the other");
    expect(model.contentHeight() == 4.0F * 1000.0F + 3.0F * DocumentModel::kPageGap, "the higher page sets the row");
    model.setSpreads(false);
    expect(model.rowCount() == 6 && model.pageBox(2).y0 == 2.0F * (1000.0F * model.zoom() + DocumentModel::kPageGap), "back to one page a row");
    model.reset(2, 500.0F, 1000.0F);
    model.setSpreads(true);
    expect(model.rowCount() == 1 && model.rowPages(0) == Row{0, 1}, "two pages share the only row");
    model.reset(1, 500.0F, 1000.0F);
    expect(model.rowCount() == 1 && model.zoom() == 1002.0F / 500.0F && model.widestRow() == 1002.0F, "one page has no partner to make room for");
    model.reset(0, 500.0F, 1000.0F);
    expect(model.rowCount() == 0 && model.contentHeight() == 0.0F && model.pageAt(10.0F) == 0, "no pages");
  }

  // Turned pages change sides, take their search hits along and are fitted whole.
  {
    const PageSize page{500.0F, 1000.0F};
    const RectF corner{10.0F, 20.0F, 60.0F, 40.0F};
    const auto same = [](const RectF& a, const RectF& b) { return a.x0 == b.x0 && a.y0 == b.y0 && a.x1 == b.x1 && a.y1 == b.y1; };
    expect(same(turned(corner, 1, page), {960.0F, 10.0F, 980.0F, 60.0F}), "the top left goes to the top right");
    expect(same(turned(turned(corner, 1, page), -1, {1000.0F, 500.0F}), corner), "a turn back undoes it");
    expect(same(turned(turned(corner, 1, page), 1, {1000.0F, 500.0F}), turned(corner, 2, page)), "two quarters are a half");
    expect(same(turned(turned(corner, 2, page), 1, page), turned(corner, 3, page)), "and three go on from there");

    PageTurns turns;
    turns.turnPage(1, -1);
    turns.turnAll(1);
    expect(turns.of(0) == 1 && turns.of(1) == 0 && turns.pages.size() == 1, "all pages turn from where each one is");
    turns.turnPage(1, 1);
    expect(turns.of(1) == 1 && turns.pages.empty(), "a page turned like the rest is not one of its own");

    DocumentModel model;
    model.reset(3, 500.0F, 1000.0F);
    model.setViewportWidth(1000.0F);
    model.startSearch("word");
    for (std::size_t i = 0; i < 3; ++i) {
      model.setHits(i, {corner});
    }
    model.setTurns({.all = 1, .pages = {}});
    expect(model.pageSize(2).width == 1000.0F && model.pageSize(2).height == 500.0F && model.zoom() == 1.0F, "every page lies on its side");
    expect(same(model.hits(2)[0], turned(corner, 1, page)), "the hits turned with it");
    model.setTurns({.all = 0, .pages = {{1, 1}}});
    expect(model.pageSize(0).width == 500.0F && model.pageSize(1).width == 1000.0F && model.zoom() == 1.0F, "one wide page sets fit width");
    expect(same(model.hits(0)[0], corner) && same(model.hits(1)[0], turned(corner, 1, page)), "each page has its own turn");
    expect(model.pageBox(1).y1 - model.pageBox(1).y0 == 500.0F && model.pageBox(2).y0 == 1500.0F + 2.0F * DocumentModel::kPageGap,
           "the next page follows it");
    model.setViewportHeight(500.0F);
    model.fitPage();
    expect(model.zoom() == 0.5F, "fit page fits the highest one");
    model.setTurns({.all = 2, .pages = {}});
    expect(model.pageSize(1).width == 500.0F, "a page upside down keeps its sides");
    model.reset(3, 500.0F, 1000.0F);
    expect(model.turns() == PageTurns{}, "another document starts unturned");
  }

  // Pages of other sizes: known in the file's own orientation, also after a turn; the first page's rounding is no change.
  {
    DocumentModel model;
    model.reset(3, 595.28F, 841.89F);
    model.setViewportWidth(1000.0F);
    expect(!model.setPageSize(0, 595.276F, 841.89F) && !model.setPageSize(1, 595.276F, 841.89F), "the same size to a hundredth");
    model.setTurns({.all = 1, .pages = {}});
    expect(!model.setPageSize(1, 595.276F, 841.89F), "nor is it once turned");
    expect(model.setPageSize(2, 1000.0F, 500.0F) && model.pageSize(2).width == 500.0F && model.pageSize(2).height == 1000.0F,
           "a page of another size turns like the rest");
    expect(!model.setPageSize(2, 1000.0F, 500.0F) && !model.setPageSize(3, 1.0F, 1.0F) && !model.setPageSize(1, 0.0F, 9.0F),
           "no change, no such page, no size");
    model.setTurns({});
    expect(model.pageSize(2).width == 1000.0F && model.pageSize(0).width == 595.28F && model.zoom() == 1.0F, "the wide page fits the width");
  }

  // Fit-width zoom follows the viewport; pages stack with the gap; pageAt finds the page under a y.
  {
    DocumentModel model;
    model.reset(3, 500.0F, 1000.0F);
    model.setViewportWidth(1000.0F);
    expect(model.zoom() == 2.0F, "fit width zoom");
    const auto second = model.pageBox(1);
    expect(second.y0 == 2000.0F + DocumentModel::kPageGap, "second page top");
    expect(model.pageAt(second.y0 + 1.0F) == 1 && model.pageAt(1e9F) == 2, "page under y");
    model.zoomBy(0.5F);
    model.setViewportWidth(2000.0F);
    expect(model.zoom() == 1.0F && model.fit() == DocumentModel::Fit::None, "a user zoom stops following the viewport");
    // Fit page takes the smaller of the width and height fits, and follows a new height.
    model.setViewportHeight(1500.0F);
    model.fitPage();
    expect(model.zoom() == 1.5F, "fit page by height");
    expect(model.setViewportHeight(3000.0F) && model.zoom() == 3.0F, "fit page follows the height");
    model.setViewportWidth(500.0F);
    expect(model.zoom() == 1.0F, "fit page by width");
  }

  {
    DocumentModel model;
    model.reset(2000, 612, 792);
    model.setViewportWidth(960);
    const auto top = static_cast<float>(1999 * (792.0 * model.zoom() + DocumentModel::kPageGap));
    expect(model.pageBox(1999).y0 == top && model.pageAt(top) == 1999, "fractional fit keeps the final page aligned");
    expect(model.pageAt(top - 1) == 1998, "the gap belongs to the preceding page");
    model.setPageSize(0, 792, 612);
    model.setZoom(2);
    expect(model.pageBox(1).y0 == 1236 && model.contentWidth() == 1584, "changed page dimensions survive zoom");
    model.setPageSize(0, 500, 500);
    expect(model.contentWidth() == 1224 && model.pageAt(1012) == 1, "a narrower first page updates both axes");
    model.reset(0, 612, 792);
    expect(model.contentHeight() == 0 && model.pageAt(0) == 0, "empty document clears geometry");
  }

  return g_failures == 0 ? 0 : 1;
}
