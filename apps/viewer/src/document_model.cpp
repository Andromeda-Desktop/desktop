#include "document_model.h"

#include <algorithm>
#include <format>

namespace viewer {

  namespace {
    const std::vector<RectF> kNoHits;
  }

  float ColumnAxis::pointAt(float view, float scale) const { return origin + (scroll - origin + view - shift) / scale; }

  void ColumnAxis::grip(float view, float scale) {
    const float point = pointAt(view, scale);
    shift += (origin - point) * (1.0F - scale);
    origin = point;
  }

  void ColumnAxis::relayout(
      float before, float after, float factor, float view, float lastScroll, float scale, float scaleSpeed
  ) {
    const float scrolled = std::clamp(after + (pointAt(view, scale) - before) * factor - view, 0.0F, lastScroll);
    const float next = scale / factor;
    shift += (origin - scroll) + scale * (before - origin) - view - next * (after - (scrolled + view));
    speed += scaleSpeed * (before - origin) - scaleSpeed / factor * (after - (scrolled + view));
    scroll = scrolled;
    origin = scrolled + view;
  }

  void DocumentModel::reset(std::size_t pageCount, float firstWidthPt, float firstHeightPt) {
    if (firstWidthPt > 0.0F && firstHeightPt > 0.0F) {
      m_defaultWidth = firstWidthPt;
      m_defaultHeight = firstHeightPt;
    }
    m_pageCount = pageCount;
    m_sizes.clear();
    m_rowTopsPt.clear();
    m_fit = Fit::Width;
    clearSearch();
  }

  void DocumentModel::setPageSize(std::size_t page, float widthPt, float heightPt) {
    if (page < m_pageCount && widthPt > 0.0F && heightPt > 0.0F) {
      if (m_sizes.empty()) {
        if (widthPt == m_defaultWidth && heightPt == m_defaultHeight) {
          return;
        }
        m_sizes.assign(m_pageCount, Size{m_defaultWidth, m_defaultHeight});
      }
      m_sizes[page] = {widthPt, heightPt};
      m_rowTopsPt.clear();
    }
  }

  void DocumentModel::setViewportWidth(float width) { m_viewportWidth = std::max(0.0F, width); }

  bool DocumentModel::setViewportHeight(float height) {
    const float before = zoom();
    m_viewportHeight = std::max(0.0F, height);
    return zoom() != before;
  }

  float DocumentModel::zoom() const noexcept {
    if (m_fit == Fit::None || m_viewportWidth <= 0.0F) {
      return m_zoom;
    }
    float fit = m_spreads && m_pageCount > 1 ? (m_viewportWidth - kSpreadGap) / (2.0F * m_defaultWidth) : m_viewportWidth / m_defaultWidth;
    if (m_fit == Fit::Page && m_viewportHeight > 0.0F) {
      fit = std::min(fit, m_viewportHeight / m_defaultHeight);
    }
    return std::clamp(fit, kMinZoom, kMaxZoom);
  }

  void DocumentModel::setZoom(float zoom) {
    m_zoom = std::clamp(zoom, kMinZoom, kMaxZoom);
    m_fit = Fit::None;
  }

  void DocumentModel::zoomBy(float factor) { setZoom(zoom() * factor); }

  void DocumentModel::fitWidth() { m_fit = Fit::Width; }

  void DocumentModel::fitPage() { m_fit = Fit::Page; }

  void DocumentModel::setSpreads(bool spreads) {
    m_spreads = spreads;
    m_rowTopsPt.clear();
  }

  std::size_t DocumentModel::rowCount() const { return m_pageCount == 0 ? 0 : rowOf(m_pageCount - 1) + 1; }

  std::size_t DocumentModel::rowOf(std::size_t page) const {
    if (!m_spreads) {
      return page;
    }
    return m_pageCount > 2 ? (page + 1) / 2 : page / 2;
  }

  std::pair<std::size_t, std::size_t> DocumentModel::rowPages(std::size_t row) const {
    if (!m_spreads) {
      return {row, row};
    }
    const std::size_t last = m_pageCount - 1;
    if (m_pageCount <= 2) {
      return {2 * row, std::min(2 * row + 1, last)};
    }
    return row == 0 ? std::pair<std::size_t, std::size_t>{0, 0} : std::pair{2 * row - 1, std::min(2 * row, last)};
  }

  std::size_t DocumentModel::stepRow(std::size_t page, int direction) const {
    const std::size_t row = rowOf(page);
    if (direction < 0) {
      return row == 0 ? 0 : rowPages(row - 1).first;
    }
    return rowPages(std::min(row + 1, rowCount() - 1)).first;
  }

  void DocumentModel::indexPages() const {
    if (!m_rowTopsPt.empty()) {
      return;
    }
    const std::size_t rows = rowCount();
    m_rowTopsPt.reserve(rows + 1);
    m_rowTopsPt.push_back(0.0);
    m_widestPt = 0.0F;
    m_widestIsSpread = false;
    for (std::size_t row = 0; row < rows; ++row) {
      const auto [first, last] = rowPages(row);
      Size whole = size(first);
      if (last != first) {
        whole.width += size(last).width;
        whole.height = std::max(whole.height, size(last).height);
      }
      m_rowTopsPt.push_back(m_rowTopsPt.back() + whole.height);
      if (whole.width > m_widestPt) {
        m_widestPt = whole.width;
        m_widestIsSpread = last != first;
      }
    }
  }

  float DocumentModel::rowTop(std::size_t row) const {
    if (m_sizes.empty()) {
      return static_cast<float>(static_cast<double>(row) * (static_cast<double>(m_defaultHeight) * zoom() + kPageGap));
    }
    indexPages();
    return static_cast<float>(m_rowTopsPt[row] * zoom() + static_cast<double>(row) * kPageGap);
  }

  float DocumentModel::widestRow() const {
    if (m_pageCount == 0) {
      return 0.0F;
    }
    if (m_sizes.empty()) {
      return m_spreads && m_pageCount > 1 ? 2.0F * m_defaultWidth * zoom() + kSpreadGap : m_defaultWidth * zoom();
    }
    indexPages();
    return m_widestPt * zoom() + (m_widestIsSpread ? kSpreadGap : 0.0F);
  }

  float DocumentModel::contentWidth() const { return std::max(m_viewportWidth, widestRow()); }

  RectF DocumentModel::pageBox(std::size_t page) const {
    if (page >= m_pageCount) {
      const float y = rowTop(rowCount());
      return {0.0F, y, 0.0F, y};
    }
    const std::size_t row = rowOf(page);
    const auto [first, last] = rowPages(row);
    const Size own = size(page);
    const float width = own.width * zoom();
    float rowWidth = width;
    float x = 0.0F;
    if (first != last) {
      rowWidth = (size(first).width + size(last).width) * zoom() + kSpreadGap;
      x = page == last ? rowWidth - width : 0.0F;
    }
    x += (contentWidth() - rowWidth) / 2.0F;
    const float top = rowTop(row);
    const float bottom = rowTop(row + 1) - kPageGap;
    // The lower of the two pages stands in the middle of the higher one.
    const float inset = first == last ? 0.0F : std::max(0.0F, (bottom - top - own.height * zoom()) / 2.0F);
    return {x, top + inset, x + width, bottom - inset};
  }

  float DocumentModel::contentHeight() const {
    return m_pageCount == 0 ? 0.0F : rowTop(rowCount()) - kPageGap;
  }

  std::size_t DocumentModel::pageAt(float y) const {
    std::size_t first = 0;
    std::size_t end = rowCount();
    while (first + 1 < end) {
      const auto mid = first + (end - first) / 2;
      if (rowTop(mid) <= y) {
        first = mid;
      } else {
        end = mid;
      }
    }
    return m_pageCount == 0 ? 0 : rowPages(first).first;
  }

  std::pair<std::size_t, std::size_t> DocumentModel::visiblePages(float top, float bottom) const {
    return {pageAt(top), m_pageCount == 0 ? 0 : rowPages(rowOf(pageAt(bottom))).second};
  }

  void DocumentModel::startSearch(std::string query, std::size_t page, float topPt) {
    clearSearch();
    m_searchPage = page;
    m_searchTop = topPt;
    m_query = std::move(query);
    m_hits.assign(m_pageCount, {});
  }

  bool DocumentModel::selectInitialHit() {
    if (m_current || !m_scanned) {
      return false;
    }
    // Called after each ordered reply. Earlier pages count, but do not
    // steal focus while there may still be a match ahead of the viewport.
    const auto page = m_scanned - 1;
    if (page >= m_searchPage) {
      const auto& hits = m_hits[page];
      for (std::size_t i = 0; i < hits.size(); ++i) {
        if (page > m_searchPage || hits[i].y0 >= m_searchTop) {
          m_current = HitRef{page, i};
          return true;
        }
      }
    }
    return searchDone() && nextHit(0);
  }

  void DocumentModel::clearSearch() {
    m_query.clear();
    m_hits.clear();
    m_scanned = 0;
    m_hitCount = 0;
    m_current.reset();
  }

  std::optional<std::size_t> DocumentModel::nextPageToScan() const {
    if (m_query.empty() || m_scanned >= m_pageCount) {
      return std::nullopt;
    }
    return m_scanned;
  }

  void DocumentModel::setHits(std::size_t page, std::vector<RectF> hitsPt) {
    // Pages are scanned in order; a late reply for an older search or page does not count.
    if (m_query.empty() || page != m_scanned || page >= m_hits.size()) {
      return;
    }
    m_hitCount += hitsPt.size();
    m_hits[page] = std::move(hitsPt);
    ++m_scanned;
  }

  const std::vector<RectF>& DocumentModel::hits(std::size_t page) const {
    return page < m_hits.size() ? m_hits[page] : kNoHits;
  }

  std::size_t DocumentModel::currentOrdinal() const {
    if (!m_current) {
      return 0;
    }
    std::size_t ordinal = m_current->index + 1;
    for (std::size_t i = 0; i < m_current->page; ++i) {
      ordinal += m_hits[i].size();
    }
    return ordinal;
  }

  bool DocumentModel::nextHit(std::size_t fromPage) {
    if (m_hitCount == 0) {
      return false;
    }
    if (m_current && m_current->index + 1 < m_hits[m_current->page].size()) {
      ++m_current->index;
      return true;
    }
    const std::size_t start = m_current ? m_current->page + 1 : fromPage;
    for (std::size_t step = 0; step < m_scanned; ++step) {
      const std::size_t page = (start + step) % m_scanned;
      if (!m_hits[page].empty()) {
        m_current = HitRef{page, 0};
        return true;
      }
    }
    return false;
  }

  bool DocumentModel::previousHit(std::size_t fromPage) {
    if (m_hitCount == 0) {
      return false;
    }
    if (m_current && m_current->index > 0) {
      --m_current->index;
      return true;
    }
    const std::size_t start = m_current ? m_current->page + m_scanned - 1 : std::min(fromPage, m_scanned - 1);
    for (std::size_t step = 0; step < m_scanned; ++step) {
      const std::size_t page = (start + m_scanned - step) % m_scanned;
      if (!m_hits[page].empty()) {
        m_current = HitRef{page, m_hits[page].size() - 1};
        return true;
      }
    }
    return false;
  }

} // namespace viewer
