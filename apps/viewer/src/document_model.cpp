#include "document_model.h"

#include <algorithm>
#include <format>

namespace viewer {

  namespace {
    const std::vector<RectF> kNoHits;
  }

  void ImageViewport::reset(float width, float height) {
    m_width = std::max(1.0F, width);
    m_height = std::max(1.0F, height);
    fit();
  }

  void ImageViewport::resize(float width, float height) {
    const float oldW = m_viewW;
    const float oldH = m_viewH;
    m_viewW = std::max(1.0F, width);
    m_viewH = std::max(1.0F, height);
    if (m_fit) {
      fit();
    } else {
      pan((m_viewW - oldW) / 2.0F, (m_viewH - oldH) / 2.0F);
    }
  }

  void ImageViewport::fit() {
    m_fit = true;
    m_scale = std::min(m_viewW / m_width, m_viewH / m_height);
    pan(0.0F, 0.0F);
  }

  void ImageViewport::zoomAt(float scale, float x, float y) {
    const float fitScale = std::min(m_viewW / m_width, m_viewH / m_height);
    const float next = std::clamp(scale, std::min(fitScale, DocumentModel::kMinZoom),
                                 std::max(fitScale, DocumentModel::kMaxZoom));
    const float factor = next / m_scale;
    m_fit = false;
    m_scale = next;
    pan((x - m_left) * (1.0F - factor), (y - m_top) * (1.0F - factor));
  }

  void ImageViewport::pan(float dx, float dy) {
    const auto place = [](float origin, float spare) {
      return spare >= 0.0F ? spare / 2.0F : std::clamp(origin, spare, 0.0F);
    };
    m_left = place(m_left + dx, m_viewW - m_width * m_scale);
    m_top = place(m_top + dy, m_viewH - m_height * m_scale);
  }

  RectF ImageViewport::bounds() const {
    return {m_left, m_top, m_left + m_width * m_scale, m_top + m_height * m_scale};
  }

  void DocumentModel::reset(std::size_t pageCount, float firstWidthPt, float firstHeightPt) {
    if (firstWidthPt > 0.0F && firstHeightPt > 0.0F) {
      m_defaultWidth = firstWidthPt;
      m_defaultHeight = firstHeightPt;
    }
    m_pageCount = pageCount;
    m_sizes.clear();
    m_heightsPt.clear();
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
      m_heightsPt.clear();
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
    float fit = m_viewportWidth / m_defaultWidth;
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

  void DocumentModel::indexPages() const {
    if (!m_heightsPt.empty()) {
      return;
    }
    m_heightsPt.reserve(m_sizes.size() + 1);
    m_heightsPt.push_back(0.0);
    m_widestPt = 0.0F;
    for (const Size& size : m_sizes) {
      m_heightsPt.push_back(m_heightsPt.back() + size.height);
      m_widestPt = std::max(m_widestPt, size.width);
    }
  }

  float DocumentModel::pageTop(std::size_t page) const {
    if (m_sizes.empty()) {
      return static_cast<float>(static_cast<double>(page) * (static_cast<double>(m_defaultHeight) * zoom() + kPageGap));
    }
    indexPages();
    return static_cast<float>(m_heightsPt[page] * zoom() + static_cast<double>(page) * kPageGap);
  }

  float DocumentModel::widestPage() const {
    if (m_sizes.empty()) {
      return m_pageCount == 0 ? 0.0F : m_defaultWidth * zoom();
    }
    indexPages();
    return m_widestPt * zoom();
  }

  float DocumentModel::contentWidth() const { return std::max(m_viewportWidth, widestPage()); }

  RectF DocumentModel::pageBox(std::size_t page) const {
    const float y = pageTop(std::min(page, m_pageCount));
    if (page >= m_pageCount) {
      return {0.0F, y, 0.0F, y};
    }
    const float width = (m_sizes.empty() ? m_defaultWidth : m_sizes[page].width) * zoom();
    const float x = (contentWidth() - width) / 2.0F;
    return {x, y, x + width, pageTop(page + 1) - kPageGap};
  }

  float DocumentModel::contentHeight() const {
    return m_pageCount == 0 ? 0.0F : pageTop(m_pageCount) - kPageGap;
  }

  std::size_t DocumentModel::pageAt(float y) const {
    std::size_t first = 0;
    std::size_t end = m_pageCount;
    while (first + 1 < end) {
      const auto mid = first + (end - first) / 2;
      if (pageTop(mid) <= y) {
        first = mid;
      } else {
        end = mid;
      }
    }
    return first;
  }

  std::pair<std::size_t, std::size_t> DocumentModel::visiblePages(float top, float bottom) const {
    return {pageAt(top), pageAt(bottom)};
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
