#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace viewer {

  struct RectF {
    float x0 = 0.0F;
    float y0 = 0.0F;
    float x1 = 0.0F;
    float y1 = 0.0F;
  };

  struct PageSize {
    float width = 0.0F;
    float height = 0.0F;
  };

  // Where an area of a page of this size goes when the page turns by `quarters` clockwise (negative: back).
  [[nodiscard]] RectF turned(const RectF& area, int quarters, PageSize page);

  // How far the pages of a document are turned to read them, in quarters clockwise (0..3). The file keeps its own.
  struct PageTurns {
    int all = 0;
    std::map<std::size_t, int> pages; // the ones turned unlike the rest

    [[nodiscard]] int of(std::size_t page) const;
    void turnPage(std::size_t page, int quarters);
    void turnAll(int quarters);
    bool operator==(const PageTurns&) const = default;
  };

  // One axis of the page column while a zoom draws it off its layout: column point p shows in the view at
  // shift + origin + scale * (p - origin) - scroll.
  struct ColumnAxis {
    float scroll = 0.0F;
    float origin = 0.0F;
    float shift = 0.0F;
    float speed = 0.0F; // of `shift`, px per second

    [[nodiscard]] float pointAt(float view, float scale) const;
    // Later scales keep the column point under `view` there; the picture stays.
    void grip(float view, float scale);
    // The layout grew by `factor` and moved a page from `before` to `after`. Scrolls, within 0 and `lastScroll`, so that
    // the page point under `view` stays there; at scale / factor the picture and its speed go on.
    void relayout(float before, float after, float factor, float view, float lastScroll, float scale, float scaleSpeed);
  };

  // Page geometry, zoom and search state of one open PDF; no I/O, no rendering.
  class DocumentModel {
  public:
    static constexpr float kPageGap = 12.0F;
    static constexpr float kSpreadGap = 2.0F; // between the two pages of a spread
    static constexpr float kMinZoom = 0.25F;
    static constexpr float kMaxZoom = 8.0F;

    // Sizes in points; pages whose size is not known yet take the first page's size.
    void reset(std::size_t pageCount, float firstWidthPt, float firstHeightPt);
    // The size a page has in the file, before its turn. True when the page changed.
    bool setPageSize(std::size_t page, float widthPt, float heightPt);
    // Pages came, went or moved: their sizes from now on, in the file, and how each is turned to read it. The zoom stays; the
    // search starts anew.
    void setPages(const std::vector<PageSize>& sizes, PageTurns turns);
    [[nodiscard]] std::size_t pageCount() const noexcept { return m_pageCount; }
    // In points, as the page shows.
    [[nodiscard]] PageSize pageSize(std::size_t page) const { return size(page); }

    // The sizes and the search hits go round with the pages.
    void setTurns(PageTurns turns);
    [[nodiscard]] const PageTurns& turns() const noexcept { return m_turns; }

    // Zoom: points to logical px. Fit width and fit page show the widest row and the highest one whole, and follow the viewport until the user zooms.
    enum class Fit : std::uint8_t { None, Width, Page };
    void setViewportWidth(float width);
    // True when the zoom changed.
    bool setViewportHeight(float height);
    void setZoom(float zoom);
    void zoomBy(float factor);
    void fitWidth();
    void fitPage();
    [[nodiscard]] float zoom() const;
    [[nodiscard]] Fit fit() const noexcept { return m_fit; }

    // Two pages side by side, as in an open book: the first page stands alone, unless the document has just two.
    void setSpreads(bool spreads);
    [[nodiscard]] bool spreads() const noexcept { return m_spreads; }
    [[nodiscard]] std::size_t rowCount() const;
    // The pages of a row, both ends included.
    [[nodiscard]] std::pair<std::size_t, std::size_t> rowPages(std::size_t row) const;
    // The pages of the row `page` is in.
    [[nodiscard]] std::pair<std::size_t, std::size_t> rowAt(std::size_t page) const { return rowPages(rowOf(page)); }
    // The first page of the row before (-1) or after (1) the one `page` is in; the nearest end past the document.
    [[nodiscard]] std::size_t stepRow(std::size_t page, int direction) const;

    // Page boxes in logical px: rows of one page, or of a spread, stacked top to bottom with kPageGap between them.
    [[nodiscard]] RectF pageBox(std::size_t page) const;
    [[nodiscard]] float contentHeight() const;
    [[nodiscard]] float contentWidth() const;
    [[nodiscard]] float widestRow() const;
    // The first page of the row under content y (the last row below the end).
    [[nodiscard]] std::size_t pageAt(float y) const;
    // A point of a page, in points from its top left corner; it may lie outside the page.
    struct PagePoint {
      std::size_t page = 0;
      float x = 0.0F;
      float y = 0.0F;
    };
    // The same place, measured on the page it is on or nearest to: where a drag that began on another page is now.
    [[nodiscard]] PagePoint nearestPage(PagePoint from) const;
    // Pages that intersect [top, bottom].
    [[nodiscard]] std::pair<std::size_t, std::size_t> visiblePages(float top, float bottom) const;

    // Search: hits arrive per page in points; the current hit moves in page order and wraps.
    // `near`: where the current match was; on `page` the one closest to it is taken instead of the first below `topPt`.
    void startSearch(std::string query, std::size_t page = 0, float topPt = 0.0F, std::optional<RectF> near = std::nullopt);
    bool selectInitialHit();
    void clearSearch();
    [[nodiscard]] const std::string& query() const noexcept { return m_query; }
    void setHits(std::size_t page, std::vector<RectF> hitsPt);
    [[nodiscard]] bool searchDone() const noexcept { return m_scanned == m_pageCount; }
    // The next page to scan, if any.
    [[nodiscard]] std::optional<std::size_t> nextPageToScan() const;
    [[nodiscard]] std::size_t hitCount() const noexcept { return m_hitCount; }
    // 1-based ordinal of the current hit, 0 when there is none.
    [[nodiscard]] std::size_t currentOrdinal() const;
    [[nodiscard]] const std::vector<RectF>& hits(std::size_t page) const;
    struct HitRef {
      std::size_t page = 0;
      std::size_t index = 0;
    };
    [[nodiscard]] std::optional<HitRef> currentHit() const noexcept { return m_current; }
    void setCurrentHit(HitRef hit) { m_current = hit; }
    // Moves to the next (or previous) hit at or after `fromPage` on the first call; false when there is none.
    bool nextHit(std::size_t fromPage);
    bool previousHit(std::size_t fromPage);

  private:
    void indexPages() const;
    [[nodiscard]] std::size_t rowOf(std::size_t page) const;
    [[nodiscard]] float rowTop(std::size_t row) const;

    std::size_t m_pageCount = 0;
    [[nodiscard]] PageSize size(std::size_t page) const {
      return m_sizes.empty() ? PageSize{m_defaultWidth, m_defaultHeight} : m_sizes[page];
    }

    PageTurns m_turns;
    std::vector<PageSize> m_sizes; // empty while every page has the default size
    mutable std::vector<double> m_rowTopsPt; // the rows' heights added up, without the gaps
    mutable float m_widestPt = 0.0F;         // of the rows, without the gap of a spread
    mutable bool m_widestIsSpread = false;
    mutable float m_highestPt = 0.0F;
    bool m_spreads = false;
    float m_defaultWidth = 612.0F;
    float m_defaultHeight = 792.0F;
    float m_viewportWidth = 0.0F;
    float m_viewportHeight = 0.0F;
    float m_zoom = 1.0F;
    Fit m_fit = Fit::Width;

    std::string m_query;
    std::vector<std::vector<RectF>> m_hits;
    std::size_t m_scanned = 0;
    std::size_t m_hitCount = 0;
    std::size_t m_searchPage = 0;
    float m_searchTop = 0.0F;
    std::optional<RectF> m_searchNear;
    std::optional<HitRef> m_current;
  };

} // namespace viewer
