#include "document_model.h"

#include <print>
#include <string>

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

  {
    viewer::ImageViewport photo;
    photo.reset(4000, 2400);
    photo.resize(500, 300);
    expect(photo.zoom() == 0.125F, "large photo fits below the minimum PDF scale");
    photo.zoomAt(photo.zoom() * 1.25F, 400, 100);
    const auto enlarged = photo.bounds();
    expect(enlarged.x0 == -100 && enlarged.y0 == -25 &&
               (400 - enlarged.x0) / photo.zoom() == 3200 && (100 - enlarged.y0) / photo.zoom() == 800,
           "Ctrl+= keeps the source pixel under the pointer");
    photo.pan(-900, 800);
    expect(photo.bounds().x1 == 500 && photo.bounds().y0 == 0, "a drag stops at the image edges");
    photo.fit();
    const auto reset = photo.bounds();
    expect(reset.x0 == 0 && reset.y0 == 0 && reset.x1 == 500 && reset.y1 == 300, "Ctrl+0 fits again");
    photo.resize(700, 300);
    expect(photo.bounds().x0 == 100 && photo.bounds().x1 == 600, "fit recentres when the sidebar closes");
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
