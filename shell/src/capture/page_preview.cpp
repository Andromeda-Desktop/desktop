#include "capture/page_preview.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace capture {

  void
  PagePreview::update(const page_stitcher::PageStitcher& page, const page_stitcher::Outcome& outcome, int viewRows) {
    if (page.empty() || m_width <= 0 || m_rows <= 0) {
      return;
    }
    const auto* grew = std::get_if<page_stitcher::Grew>(&outcome);
    if (grew != nullptr) {
      m_newest = grew->at;
      if (grew->at == page_stitcher::Edge::Start) {
        m_startRows += grew->rows;
      }
    }
    const double scale = static_cast<double>(m_width) / page.width();
    // In rows from the first picture's top.
    const int low = -m_startRows;
    const int high = low + page.height();
    const auto below = [scale](int row) { return static_cast<std::int64_t>(std::floor(row * scale)); };
    const auto above = [scale](int row) { return static_cast<std::int64_t>(std::ceil(row * scale)); };
    const std::int64_t first = below(low);
    const std::int64_t end = above(high);

    if (m_lines.empty()) {
      m_first = first;
    }
    for (; m_first < first && !m_lines.empty(); ++m_first) {
      m_lines.pop_front();
    }
    for (; m_first > first; --m_first) {
      m_lines.emplace_front();
    }
    m_lines.resize(static_cast<std::size_t>(end - first));

    // What may differ from the last picture: the new rows and one view next to them.
    int from = low;
    int to = high;
    if (grew != nullptr) {
      if (grew->at == page_stitcher::Edge::End) {
        from = std::max(low, high - grew->rows - viewRows);
      } else {
        to = std::min(high, low + grew->rows + viewRows);
      }
    }
    for (std::int64_t line = first; line < end; ++line) {
      auto& pixels = m_lines[static_cast<std::size_t>(line - first)];
      if (pixels.empty() || (line >= below(from) && line < above(to))) {
        pixels = scaledLine(page, line, scale);
      }
    }
  }

  // The mean of the page's pixels that fall on each pixel of the line.
  std::vector<std::uint8_t>
  PagePreview::scaledLine(const page_stitcher::PageStitcher& page, std::int64_t line, double scale) const {
    const auto source = [scale](std::int64_t at) { return static_cast<std::int64_t>(std::floor(at / scale)); };
    const auto top = static_cast<int>(std::clamp<std::int64_t>(source(line) + m_startRows, 0, page.height() - 1));
    const auto bottom =
        static_cast<int>(std::clamp<std::int64_t>(source(line + 1) + m_startRows, top + 1, page.height()));
    std::vector<std::uint32_t> sums(static_cast<std::size_t>(m_width) * 4U, 0);
    std::vector<std::uint32_t> counts(static_cast<std::size_t>(m_width), 0);
    for (int y = top; y < bottom; ++y) {
      const auto row = page.row(y);
      for (int x = 0; x < m_width; ++x) {
        const auto left = static_cast<int>(std::clamp<std::int64_t>(source(x), 0, page.width() - 1));
        const auto right = static_cast<int>(std::clamp<std::int64_t>(source(x + 1), left + 1, page.width()));
        for (int column = left; column < right; ++column) {
          for (std::size_t channel = 0; channel < 4; ++channel) {
            sums[static_cast<std::size_t>(x) * 4U + channel] += row[static_cast<std::size_t>(column) * 4U + channel];
          }
        }
        counts[static_cast<std::size_t>(x)] += static_cast<std::uint32_t>(right - left);
      }
    }
    std::vector<std::uint8_t> out(sums.size());
    for (std::size_t i = 0; i < out.size(); ++i) {
      out[i] = static_cast<std::uint8_t>(sums[i] / counts[i / 4U]);
    }
    return out;
  }

  ScreencopyImage PagePreview::window() const {
    const std::size_t rows = std::min(m_lines.size(), static_cast<std::size_t>(std::max(0, m_rows)));
    const std::size_t from = m_newest == page_stitcher::Edge::End ? m_lines.size() - rows : 0;
    ScreencopyImage out{.width = m_width, .height = static_cast<int>(rows), .yInvert = false, .rgba = {}};
    out.rgba.reserve(rows * static_cast<std::size_t>(m_width) * 4U);
    for (std::size_t i = from; i < from + rows; ++i) {
      out.rgba.insert(out.rgba.end(), m_lines[i].begin(), m_lines[i].end());
    }
    return out;
  }

} // namespace capture
