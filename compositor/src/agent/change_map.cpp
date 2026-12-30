#include "agent/change_map.h"

#include <algorithm>
#include <cstddef>
#include <limits>

namespace andromeda::agent {

  namespace {
    // Above this many boxes neighbours in reading order are joined first, which bounds the search for the best pair.
    constexpr std::size_t kSearchLimit = 32;

    Rect join(const Rect& a, const Rect& b) {
      const int x = std::min(a.x, b.x);
      const int y = std::min(a.y, b.y);
      return {
          .x = x,
          .y = y,
          .width = std::max(a.x + a.width, b.x + b.width) - x,
          .height = std::max(a.y + a.height, b.y + b.height) - y,
      };
    }

    std::int64_t area(const Rect& r) { return static_cast<std::int64_t>(r.width) * r.height; }

    void reduce(std::vector<Rect>& rects) {
      while (rects.size() > kSearchLimit) {
        std::vector<Rect> joined;
        joined.reserve((rects.size() + 1) / 2);
        for (std::size_t i = 0; i < rects.size(); i += 2) {
          joined.push_back(i + 1 < rects.size() ? join(rects[i], rects[i + 1]) : rects[i]);
        }
        rects = std::move(joined);
      }
      // Joins the pair that adds the fewest pixels; a join that adds none is always taken.
      while (rects.size() > 1) {
        std::int64_t best = std::numeric_limits<std::int64_t>::max();
        std::size_t first = 0;
        std::size_t second = 0;
        for (std::size_t i = 0; i < rects.size(); ++i) {
          for (std::size_t j = i + 1; j < rects.size(); ++j) {
            const std::int64_t added = area(join(rects[i], rects[j])) - area(rects[i]) - area(rects[j]);
            if (added < best) {
              best = added;
              first = i;
              second = j;
            }
          }
        }
        if (best > 0 && rects.size() <= ChangeMap::kMaxRects) {
          return;
        }
        rects[first] = join(rects[first], rects[second]);
        rects.erase(rects.begin() + static_cast<std::ptrdiff_t>(second));
      }
    }
  } // namespace

  void ChangeMap::resize(int width, int height) {
    width = std::max(width, 0);
    height = std::max(height, 0);
    if (width == m_width && height == m_height) {
      return;
    }
    m_width = width;
    m_height = height;
    m_columns = (width + kTile - 1) / kTile;
    m_rows = (height + kTile - 1) / kTile;
    m_sizedRev = ++m_rev;
    m_tiles.assign(static_cast<std::size_t>(m_columns) * static_cast<std::size_t>(m_rows), m_rev);
  }

  void ChangeMap::mark(const Rect& area) {
    const int left = std::max(area.x, 0);
    const int top = std::max(area.y, 0);
    const int right = std::min(area.x + area.width, m_width);
    const int bottom = std::min(area.y + area.height, m_height);
    if (left >= right || top >= bottom) {
      return;
    }
    ++m_rev;
    for (int row = top / kTile; row <= (bottom - 1) / kTile; ++row) {
      const auto start = m_tiles.begin() + static_cast<std::ptrdiff_t>(row) * m_columns;
      std::fill(start + left / kTile, start + (right - 1) / kTile + 1, m_rev);
    }
  }

  Changes ChangeMap::since(std::uint64_t rev) const {
    Changes changes{.rev = m_rev, .whole = false, .rects = {}};
    if (m_tiles.empty()) {
      return changes;
    }
    if (rev < m_sizedRev || rev > m_rev) {
      changes.whole = true;
      changes.rects.push_back({.x = 0, .y = 0, .width = m_width, .height = m_height});
      return changes;
    }
    if (rev == m_rev) {
      return changes;
    }
    for (int row = 0; row < m_rows; ++row) {
      const std::size_t start = static_cast<std::size_t>(row) * static_cast<std::size_t>(m_columns);
      for (int column = 0; column < m_columns; ++column) {
        if (m_tiles[start + static_cast<std::size_t>(column)] <= rev) {
          continue;
        }
        const int from = column;
        while (column < m_columns && m_tiles[start + static_cast<std::size_t>(column)] > rev) {
          ++column;
        }
        const int x = from * kTile;
        const int y = row * kTile;
        changes.rects.push_back({
            .x = x,
            .y = y,
            .width = std::min(column * kTile, m_width) - x,
            .height = std::min(y + kTile, m_height) - y,
        });
      }
    }
    reduce(changes.rects);
    return changes;
  }

} // namespace andromeda::agent
