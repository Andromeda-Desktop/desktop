#include "document_model.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <utility>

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

  RectF turned(const RectF& area, int quarters, PageSize page) {
    switch (quarters & 3) {
    case 1:
      return {page.height - area.y1, area.x0, page.height - area.y0, area.x1};
    case 2:
      return {page.width - area.x1, page.height - area.y1, page.width - area.x0, page.height - area.y0};
    case 3:
      return {area.y0, page.width - area.x1, area.y1, page.width - area.x0};
    default:
      return area;
    }
  }

  int PageTurns::of(std::size_t page) const {
    const auto it = pages.find(page);
    return it != pages.end() ? it->second : all;
  }

  void PageTurns::turnPage(std::size_t page, int quarters) {
    const int now = (of(page) + quarters) & 3;
    if (now == all) {
      pages.erase(page);
    } else {
      pages[page] = now;
    }
  }

  void PageTurns::turnAll(int quarters) {
    all = (all + quarters) & 3;
    for (auto& [page, own] : pages) {
      own = (own + quarters) & 3;
    }
  }

  void DocumentModel::reset(std::size_t pageCount, float firstWidthPt, float firstHeightPt) {
    if (firstWidthPt > 0.0F && firstHeightPt > 0.0F) {
      m_defaultWidth = firstWidthPt;
      m_defaultHeight = firstHeightPt;
    }
    m_pageCount = pageCount;
    m_turns = {};
    m_sizes.clear();
    m_rowTopsPt.clear();
    m_fit = Fit::Width;
    clearSearch();
  }

  void DocumentModel::setPages(const std::vector<PageSize>& sizes, PageTurns turns) {
    m_pageCount = sizes.size();
    m_turns = std::move(turns);
    m_sizes = sizes;
    for (std::size_t page = 0; page < sizes.size(); ++page) {
      if (m_turns.of(page) % 2 == 1) {
        std::swap(m_sizes[page].width, m_sizes[page].height);
      }
    }
    m_rowTopsPt.clear();
    clearSearch();
  }

  bool DocumentModel::setPageSize(std::size_t page, float widthPt, float heightPt) {
    if (page >= m_pageCount || widthPt <= 0.0F || heightPt <= 0.0F) {
      return false;
    }
    if (m_turns.of(page) % 2 == 1) {
      std::swap(widthPt, heightPt);
    }
    // The first page's size is known to a hundredth of a point.
    const PageSize now = size(page);
    if (std::abs(now.width - widthPt) < 0.02F && std::abs(now.height - heightPt) < 0.02F) {
      return false;
    }
    if (m_sizes.empty()) {
      m_sizes.assign(m_pageCount, PageSize{m_defaultWidth, m_defaultHeight});
    }
    m_sizes[page] = {widthPt, heightPt};
    m_rowTopsPt.clear();
    return true;
  }

  void DocumentModel::setTurns(PageTurns turns) {
    const auto step = [&](std::size_t page) { return (turns.of(page) - m_turns.of(page)) & 3; };
    for (std::size_t page = 0; page < m_hits.size(); ++page) {
      for (RectF& hit : m_hits[page]) {
        hit = turned(hit, step(page), size(page));
      }
    }
    const bool defaults = ((turns.all - m_turns.all) & 1) != 0;
    const auto unlike = [&](const auto& entry) { return ((step(entry.first) & 1) != 0) != defaults; };
    if (m_sizes.empty() && (std::ranges::any_of(turns.pages, unlike) || std::ranges::any_of(m_turns.pages, unlike))) {
      m_sizes.assign(m_pageCount, PageSize{m_defaultWidth, m_defaultHeight});
    }
    for (std::size_t page = 0; page < m_sizes.size(); ++page) {
      if ((step(page) & 1) != 0) {
        std::swap(m_sizes[page].width, m_sizes[page].height);
      }
    }
    if (defaults) {
      std::swap(m_defaultWidth, m_defaultHeight);
    }
    m_turns = std::move(turns);
    m_rowTopsPt.clear();
  }

  void DocumentModel::setViewportWidth(float width) { m_viewportWidth = std::max(0.0F, width); }

  bool DocumentModel::setViewportHeight(float height) {
    const float before = zoom();
    m_viewportHeight = std::max(0.0F, height);
    return zoom() != before;
  }

  float DocumentModel::zoom() const {
    if (m_fit == Fit::None || m_viewportWidth <= 0.0F) {
      return m_zoom;
    }
    const bool pair = m_spreads && m_pageCount > 1;
    float width = pair ? 2.0F * m_defaultWidth : m_defaultWidth;
    float height = m_defaultHeight;
    float gap = pair ? kSpreadGap : 0.0F;
    if (!m_sizes.empty()) {
      indexPages();
      width = m_widestPt;
      height = m_highestPt;
      gap = m_widestIsSpread ? kSpreadGap : 0.0F;
    }
    float fit = (m_viewportWidth - gap) / width;
    if (m_fit == Fit::Page && m_viewportHeight > 0.0F) {
      fit = std::min(fit, m_viewportHeight / height);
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
    m_highestPt = 0.0F;
    for (std::size_t row = 0; row < rows; ++row) {
      const auto [first, last] = rowPages(row);
      PageSize whole = size(first);
      if (last != first) {
        whole.width += size(last).width;
        whole.height = std::max(whole.height, size(last).height);
      }
      m_rowTopsPt.push_back(m_rowTopsPt.back() + whole.height);
      m_highestPt = std::max(m_highestPt, whole.height);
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
    const PageSize own = size(page);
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

  DocumentModel::PagePoint DocumentModel::nearestPage(PagePoint from) const {
    if (from.page >= m_pageCount) {
      return from;
    }
    const RectF start = pageBox(from.page);
    const float x = start.x0 + from.x * zoom();
    const float y = start.y0 + from.y * zoom();
    std::size_t row = rowOf(pageAt(y));
    // The gap between two rows is shared.
    if (row + 1 < rowCount() && y > rowTop(row + 1) - kPageGap / 2.0F) {
      ++row;
    }
    const auto [first, last] = rowPages(row);
    const std::size_t page = first != last && x > (pageBox(first).x1 + pageBox(last).x0) / 2.0F ? last : first;
    const RectF box = pageBox(page);
    return {.page = page, .x = (x - box.x0) / zoom(), .y = (y - box.y0) / zoom()};
  }

  std::pair<std::size_t, std::size_t> DocumentModel::visiblePages(float top, float bottom) const {
    return {pageAt(top), m_pageCount == 0 ? 0 : rowPages(rowOf(pageAt(bottom))).second};
  }

  void DocumentModel::startSearch(std::string query, std::size_t page, float topPt, std::optional<RectF> near) {
    clearSearch();
    m_searchPage = page;
    m_searchTop = topPt;
    m_searchNear = near;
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
      if (page == m_searchPage && m_searchNear && !hits.empty()) {
        const auto away = [this](const RectF& hit) { return std::hypot(hit.x0 - m_searchNear->x0, hit.y0 - m_searchNear->y0); };
        m_current = HitRef{page, static_cast<std::size_t>(std::ranges::min_element(hits, {}, away) - hits.begin())};
        return true;
      }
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
    m_searchNear.reset();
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
