#pragma once

#include "capture/page_stitcher.h"
#include "compositors/screencopy_capture.h"

#include <cstdint>
#include <deque>
#include <vector>

namespace capture {

  // The end of a growing page that grew last, scaled to the width of the panel. A picture costs the rows that it added
  // and those of one view, however long the page is. Not thread safe: the thread that stitches updates it.
  class PagePreview {
  public:
    // In pixels of the panel.
    PagePreview(int width, int rows) : m_width(width), m_rows(rows) {}

    // After a picture that started or grew the page; `viewRows` is the height of one picture.
    void update(const page_stitcher::PageStitcher& page, const page_stitcher::Outcome& outcome, int viewRows);
    // At most `rows` high.
    [[nodiscard]] ScreencopyImage window() const;

  private:
    [[nodiscard]] std::vector<std::uint8_t>
    scaledLine(const page_stitcher::PageStitcher& page, std::int64_t line, double scale) const;

    int m_width;
    int m_rows;
    // Page rows added above the first picture: line 0 starts at that picture's top.
    int m_startRows = 0;
    std::int64_t m_first = 0; // the line that m_lines starts with
    std::deque<std::vector<std::uint8_t>> m_lines;
    page_stitcher::Edge m_newest = page_stitcher::Edge::End;
  };

} // namespace capture
