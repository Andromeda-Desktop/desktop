#include "shell/desktop_layer/edit/tidy_up.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numeric>
#include <optional>
#include <utility>

namespace desktop_edit {
  namespace {

    using desktop_widgets::GridItem;
    using desktop_widgets::GridPlace;
    using desktop_widgets::GridSpan;
    using desktop_widgets::GridSpec;
    using desktop_widgets::LayoutScreen;
    using desktop_widgets::WidgetBox;

    // Mildly keeps widgets on their own side when brightness spread is comparable.
    constexpr double kSideWeight = 0.25;

    enum class Side : std::uint8_t { Left, Right };

    int quarterCount(const GridSpan& size) { return size.quarter ? 4 : 1; }

    int itemArea(const GridSpan& size) {
      if (size.columns <= 0 || size.rows <= 0) {
        return 0;
      }
      if (size.fine) {
        constexpr int kQuarterSteps = desktop_widgets::kFinePerCell * desktop_widgets::kFinePerCell / 4;
        return std::max(1, size.columns * size.rows / kQuarterSteps);
      }
      return size.quarter ? 1 : size.columns * size.rows * 4;
    }

    std::pair<int, int> spanOf(float from, float to, float extent, int count) {
      const float scale = static_cast<float>(count) / extent;
      const int first = std::clamp(static_cast<int>(std::floor(from * scale)), 0, count - 1);
      const int last = std::clamp(static_cast<int>(std::ceil(to * scale)), first + 1, count);
      return {first, last};
    }

    struct PictureBounds {
      float offsetX = 0.0F;
      float offsetY = 0.0F;
      float width = 1.0F;
      float height = 1.0F;
    };

    PictureBounds pictureBounds(const LayoutScreen& screen, float gridWidth, float gridHeight) {
      if (screen.width > 0.0F && screen.height > 0.0F) {
        return {screen.usableX, screen.usableY, screen.width, screen.height};
      }
      return {-screen.grid.originX, -screen.grid.originY, std::max(1.0F, gridWidth), std::max(1.0F, gridHeight)};
    }

    bool lumaValid(const LumaGrid& luma) {
      return luma.columns > 0
          && luma.rows > 0
          && luma.cells.size() == static_cast<std::size_t>(luma.columns) * static_cast<std::size_t>(luma.rows);
    }

    double brightnessSpread(const LumaGrid& luma, const WidgetBox& box, const PictureBounds& bounds) {
      if (!lumaValid(luma)) {
        return 0.0;
      }
      const auto [left, right] =
          spanOf(box.x + bounds.offsetX, box.x + box.width + bounds.offsetX, bounds.width, luma.columns);
      const auto [top, bottom] =
          spanOf(box.y + bounds.offsetY, box.y + box.height + bounds.offsetY, bounds.height, luma.rows);
      double sum = 0.0;
      double sumSq = 0.0;
      int count = 0;
      for (int y = top; y < bottom; ++y) {
        const auto rowOffset = static_cast<std::size_t>(y) * static_cast<std::size_t>(luma.columns);
        for (int x = left; x < right; ++x) {
          const double v = static_cast<double>(luma.cells[rowOffset + static_cast<std::size_t>(x)]) / 255.0;
          sum += v;
          sumSq += v * v;
          ++count;
        }
      }
      if (count <= 1) {
        return 0.0;
      }
      const double mean = sum / count;
      return std::sqrt(std::max(0.0, sumSq / count - mean * mean));
    }

    bool touchesSubject(const SubjectMask* subject, const WidgetBox& box, const PictureBounds& bounds) {
      if (subject == nullptr || subject->empty()) {
        return false;
      }
      const auto [left, right] =
          spanOf(box.x + bounds.offsetX, box.x + box.width + bounds.offsetX, bounds.width, subject->width);
      const auto [top, bottom] =
          spanOf(box.y + bounds.offsetY, box.y + box.height + bounds.offsetY, bounds.height, subject->height);
      for (int y = top; y < bottom; ++y) {
        const auto rowOffset = static_cast<std::size_t>(y) * static_cast<std::size_t>(subject->width);
        for (int x = left; x < right; ++x) {
          if (subject->alpha[rowOffset + static_cast<std::size_t>(x)] >= kSubjectThreshold) {
            return true;
          }
        }
      }
      return false;
    }

    std::optional<GridPlace> bestPlace(
        const GridSpec& grid, std::span<const GridItem> seated, const GridItem& item, Side side,
        const PictureBounds& bounds, float gridWidth, const LumaGrid& luma, const SubjectMask* subject
    ) {
      const float gridRight = grid.originX + gridWidth;
      std::optional<GridPlace> bestOffSubject;
      double bestOffCost = std::numeric_limits<double>::infinity();
      std::optional<GridPlace> bestAny;
      double bestAnyCost = std::numeric_limits<double>::infinity();

      GridItem candidate = item;
      for (int row = 0; row < grid.rows; ++row) {
        for (int column = 0; column < grid.columns; ++column) {
          for (int quarter = 0; quarter < quarterCount(item.size); ++quarter) {
            // A clock starts where a cell does, too.
            candidate.place = item.size.fine
                ? GridPlace{column * desktop_widgets::kFinePerCell, row * desktop_widgets::kFinePerCell}
                : GridPlace{column, row, quarter};
            if (!desktop_widgets::fits(grid, seated, candidate)) {
              continue;
            }
            const WidgetBox box = desktop_widgets::boxOf(grid, candidate.place, item.size);
            const double edgeDist = side == Side::Left ? (box.x - grid.originX) : (gridRight - (box.x + box.width));
            const double sideNorm = gridWidth > 0.0F ? std::max(0.0, edgeDist) / gridWidth : 0.0;
            const double cost = brightnessSpread(luma, box, bounds) + kSideWeight * sideNorm;
            if (cost < bestAnyCost) {
              bestAnyCost = cost;
              bestAny = candidate.place;
            }
            if (!touchesSubject(subject, box, bounds) && cost < bestOffCost) {
              bestOffCost = cost;
              bestOffSubject = candidate.place;
            }
          }
        }
      }
      return bestOffSubject ? bestOffSubject : bestAny;
    }

  } // namespace

  std::vector<GridItem> tidyUp(
      std::span<const GridItem> items, const LayoutScreen& screen, const LumaGrid& luma, const SubjectMask* subject
  ) {
    if (items.empty() || screen.grid.columns <= 0 || screen.grid.rows <= 0) {
      return {items.begin(), items.end()};
    }

    const GridSpec& grid = screen.grid;
    const WidgetBox gridBox = desktop_widgets::boxOf(grid, {}, {grid.columns, grid.rows});
    const float gridWidth = gridBox.width;
    const float gridHeight = gridBox.height;
    const float midX = grid.originX + gridWidth * 0.5F;
    const PictureBounds bounds = pictureBounds(screen, gridWidth, gridHeight);

    std::vector<Side> sides(items.size(), Side::Left);
    std::vector<bool> pinned(items.size(), false);
    for (std::size_t i = 0; i < items.size(); ++i) {
      const WidgetBox box = desktop_widgets::boxOf(grid, items[i].place, items[i].size);
      sides[i] = (box.x + box.width * 0.5F <= midX) ? Side::Left : Side::Right;
      if (items[i].size.columns <= 0
          || items[i].size.rows <= 0
          || !desktop_widgets::fits(grid, {}, GridItem{items[i].id, items[i].size, {}})) {
        pinned[i] = true;
      }
    }

    std::vector<std::size_t> order(items.size());
    std::iota(order.begin(), order.end(), 0);
    std::ranges::stable_sort(order, [&](std::size_t a, std::size_t b) {
      return itemArea(items[a].size) > itemArea(items[b].size);
    });

    while (true) {
      std::vector<GridItem> result(items.begin(), items.end());
      std::vector<GridItem> seated;
      seated.reserve(items.size());
      for (std::size_t idx : order) {
        if (pinned[idx] && desktop_widgets::fits(grid, seated, items[idx])) {
          seated.push_back(items[idx]);
        }
      }

      bool anyFailed = false;
      for (std::size_t idx : order) {
        if (pinned[idx]) {
          continue;
        }
        const auto place = bestPlace(grid, seated, items[idx], sides[idx], bounds, gridWidth, luma, subject);
        if (!place) {
          pinned[idx] = true;
          anyFailed = true;
          continue;
        }
        result[idx].place = *place;
        result[idx].home.reset();
        seated.push_back(result[idx]);
      }

      if (!anyFailed) {
        return result;
      }
    }
  }

} // namespace desktop_edit
