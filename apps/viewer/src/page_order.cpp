#include "page_order.h"

#include <algorithm>
#include <cmath>

namespace viewer {

  GridPlan GridPlan::of(std::size_t count, float width, float cellWidth, float cellHeight, float gapX, float under) {
    GridPlan plan{.count = count, .cellWidth = cellWidth, .cellHeight = cellHeight, .gapX = gapX, .rowHeight = cellHeight + under};
    plan.columns = static_cast<std::size_t>(std::max(1.0F, std::floor((width + gapX) / (cellWidth + gapX))));
    const auto n = static_cast<float>(plan.columns);
    plan.left = std::max(0.0F, std::round((width - n * cellWidth - (n - 1.0F) * gapX) / 2.0F));
    return plan;
  }

  std::optional<std::size_t> GridPlan::pageAt(float px, float py) const {
    if (px < left || py < 0.0F) {
      return std::nullopt;
    }
    const auto column = static_cast<std::size_t>((px - left) / (cellWidth + gapX));
    const std::size_t page = static_cast<std::size_t>(py / rowHeight) * columns + column;
    if (column >= columns || page >= count || px >= x(page) + cellWidth || py >= y(page) + cellHeight) {
      return std::nullopt;
    }
    return page;
  }

  std::size_t GridPlan::gapAt(float px, float py) const {
    if (count == 0) {
      return 0;
    }
    const auto row = std::min(static_cast<std::size_t>(std::max(0.0F, py) / rowHeight), rows() - 1);
    if (columns == 1) { // one under the other: above or below the middle of a page
      const float in = py - static_cast<float>(row) * rowHeight;
      return std::min(row + (in > cellHeight / 2.0F ? 1U : 0U), count);
    }
    const float across = std::round((px - left + gapX / 2.0F) / (cellWidth + gapX));
    const auto column = static_cast<std::size_t>(std::clamp(across, 0.0F, static_cast<float>(columns)));
    return std::min(row * columns + column, count);
  }

  std::pair<std::size_t, std::size_t> GridPlan::rowsIn(float top, float bottom) const {
    if (count == 0) {
      return {0, 0};
    }
    const std::size_t last = rows() - 1;
    return {std::min(static_cast<std::size_t>(std::max(0.0F, top) / rowHeight), last),
            std::min(static_cast<std::size_t>(std::max(0.0F, bottom) / rowHeight), last)};
  }

  namespace {
    std::vector<bool> marks(std::size_t count, const std::vector<std::size_t>& chosen) {
      std::vector<bool> out(count, false);
      for (const std::size_t page : chosen) {
        if (page < count) {
          out[page] = true;
        }
      }
      return out;
    }
  } // namespace

  Order movedTo(std::size_t count, const std::vector<std::size_t>& chosen, std::size_t gap) {
    const std::vector<bool> moves = marks(count, chosen);
    Order order;
    order.reserve(count);
    const auto take = [&](std::size_t from, std::size_t to, bool which) {
      for (std::size_t i = from; i < to; ++i) {
        if (moves[i] == which) {
          order.push_back(static_cast<std::uint32_t>(i));
        }
      }
    };
    gap = std::min(gap, count);
    take(0, gap, false);
    take(0, count, true);
    take(gap, count, false);
    return order;
  }

  Order without(std::size_t count, const std::vector<std::size_t>& chosen) {
    const std::vector<bool> goes = marks(count, chosen);
    Order order;
    for (std::size_t i = 0; i < count; ++i) {
      if (!goes[i]) {
        order.push_back(static_cast<std::uint32_t>(i));
      }
    }
    return order;
  }

  Order doubled(std::size_t count, const std::vector<std::size_t>& chosen) {
    const std::vector<bool> twice = marks(count, chosen);
    Order copies;
    for (std::size_t i = 0; i < count; ++i) {
      if (twice[i]) {
        copies.push_back(static_cast<std::uint32_t>(i));
      }
    }
    Order order;
    for (std::size_t i = 0; i < count; ++i) {
      order.push_back(static_cast<std::uint32_t>(i));
      if (!copies.empty() && copies.back() == i) {
        order.insert(order.end(), copies.begin(), copies.end());
      }
    }
    return order;
  }

  std::vector<PageRange> splitEvery(std::size_t count, std::size_t each) {
    std::vector<PageRange> out;
    for (std::size_t page = 0; page < count && each > 0; page = out.back().second) {
      out.emplace_back(page, page + std::min(each, count - page));
    }
    return out;
  }

  std::vector<PageRange> splitAt(std::size_t count, std::vector<std::size_t> starts) {
    starts.push_back(0);
    std::ranges::sort(starts);
    std::vector<PageRange> out;
    for (const std::size_t page : starts) {
      if (page >= count || (!out.empty() && out.back().first == page)) {
        continue;
      }
      if (!out.empty()) {
        out.back().second = page;
      }
      out.emplace_back(page, count);
    }
    return out;
  }

} // namespace viewer
