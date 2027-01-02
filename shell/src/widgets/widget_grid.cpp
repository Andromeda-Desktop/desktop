#include "widgets/widget_grid.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace desktop_widgets {
  namespace {

    // Unscaled logical px, relative to the grid origin: integers, so distance ties are exact at every scale.
    constexpr int kCell = 160;
    constexpr int kGap = 16;
    constexpr int kPitch = kCell + kGap;
    constexpr int kMini = 72;
    static_assert(kPitch == kFinePerCell * kFineStep && kGap % kFineStep == 0);
    // A free box whose middle comes this near to the grid's lies on it.
    constexpr double kMagnet = 12.0;

    int quarterCount(const GridSpan& size) { return size.quarter ? 4 : 1; }

    struct UnitBox {
      int x;
      int y;
      int width;
      int height;
    };

    UnitBox unitBox(const GridPlace& place, const GridSpan& size) {
      if (size.fine) {
        return {place.column * kFineStep, place.row * kFineStep, size.columns * kFineStep, size.rows * kFineStep};
      }
      const int quarter = size.quarter ? place.quarter : 0;
      return {
          place.column * kPitch + (quarter % 2) * (kMini + kGap),
          place.row * kPitch + (quarter / 2) * (kMini + kGap),
          size.quarter ? kMini : size.columns * kPitch - kGap,
          size.quarter ? kMini : size.rows * kPitch - kGap,
      };
    }

    // The places that a span can start at in one direction: from `first` to `last`.
    struct Range {
      int first = 0;
      int last = -1;
    };

    // Steps of the free area outside the cells: up to one step from the usable area's edge.
    int stepsOutside(float origin, float scale) {
      return std::max(0, static_cast<int>(std::floor(origin / scale / static_cast<float>(kFineStep))) - 1);
    }

    int stepsAcross(int cells) { return (cells * kPitch - kGap) / kFineStep; }

    Range columnsFor(const GridSpec& spec, const GridSpan& size) {
      if (!size.fine) {
        return {0, spec.columns - size.columns};
      }
      const int outside = stepsOutside(spec.originX, spec.scale);
      return {-outside, stepsAcross(spec.columns) + outside - size.columns};
    }

    Range rowsFor(const GridSpec& spec, const GridSpan& size) {
      if (!size.fine) {
        return {0, spec.rows - size.rows};
      }
      const int outside = stepsOutside(spec.originY, spec.scale);
      return {-outside, stepsAcross(spec.rows) + outside - size.rows};
    }

    bool inside(const GridSpec& spec, const GridPlace& place, const GridSpan& size) {
      const Range columns = columnsFor(spec, size);
      const Range rows = rowsFor(spec, size);
      const bool quarterValid = !size.quarter || (place.quarter >= 0 && place.quarter < quarterCount(size));
      return quarterValid
          && place.column >= columns.first
          && place.row >= rows.first
          && place.column <= columns.last
          && place.row <= rows.last;
    }

    bool overlaps(const UnitBox& a, const UnitBox& b) {
      return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height;
    }

  } // namespace

  std::optional<WidgetSize> namedSize(const GridSpan& span) {
    for (const WidgetSize size : {WidgetSize::Mini, WidgetSize::Small, WidgetSize::Medium, WidgetSize::Large}) {
      if (span == GridSpan(size)) {
        return size;
      }
    }
    return std::nullopt;
  }

  GridSpan GridSpan::freely(float width, float height) {
    const auto steps = [](float extent) {
      constexpr auto kTwoSteps = static_cast<float>(2 * kFineStep);
      return 2 * std::max(1, static_cast<int>(std::ceil(extent / kTwoSteps)));
    };
    GridSpan span{steps(width), steps(height)};
    span.fine = true;
    return span;
  }

  GridSpec gridFor(float width, float height, float margin, float scale) {
    const float cell = static_cast<float>(kCell) * scale;
    const float gap = static_cast<float>(kGap) * scale;
    const float pitch = static_cast<float>(kPitch) * scale;
    const auto count = [&](float extent) {
      return std::max(1, static_cast<int>(std::floor((extent - 2.0F * margin + gap) / pitch)));
    };
    const int columns = count(width);
    const int rows = count(height);
    const auto origin = [&](float extent, int cells) {
      return (extent - (static_cast<float>(cells - 1) * pitch + cell)) / 2.0F;
    };
    return {columns, rows, origin(width, columns), origin(height, rows), scale};
  }

  WidgetBox boxOf(const GridSpec& spec, const GridPlace& place, GridSpan size) {
    const UnitBox box = unitBox(place, size);
    return {
        spec.originX + static_cast<float>(box.x) * spec.scale,
        spec.originY + static_cast<float>(box.y) * spec.scale,
        static_cast<float>(box.width) * spec.scale,
        static_cast<float>(box.height) * spec.scale,
    };
  }

  std::optional<GridPlace> placeAt(const GridSpec& spec, float x, float y, GridSpan size) {
    double wantedX = (x - spec.originX) / spec.scale;
    double wantedY = (y - spec.originY) / spec.scale;
    if (size.fine) {
      const auto drawn = [](double at, int cells) {
        const double middle = (cells * kPitch - kGap) / 2.0;
        return std::abs(at - middle) <= kMagnet ? middle : at;
      };
      wantedX = drawn(wantedX, spec.columns);
      wantedY = drawn(wantedY, spec.rows);
    }
    std::optional<GridPlace> best;
    double bestDistance = std::numeric_limits<double>::infinity();
    const Range columns = columnsFor(spec, size);
    const Range rows = rowsFor(spec, size);
    // Visited by row, column, quarter, so the first of equally near places wins.
    for (int row = rows.first; row <= rows.last; ++row) {
      for (int column = columns.first; column <= columns.last; ++column) {
        for (int quarter = 0; quarter < quarterCount(size); ++quarter) {
          const GridPlace place{column, row, quarter};
          const UnitBox box = unitBox(place, size);
          const double dx = box.x + box.width / 2.0 - wantedX;
          const double dy = box.y + box.height / 2.0 - wantedY;
          const double distance = dx * dx + dy * dy;
          if (distance < bestDistance) {
            best = place;
            bestDistance = distance;
          }
        }
      }
    }
    return best;
  }

  bool fits(const GridSpec& spec, std::span<const GridItem> items, const GridItem& item) {
    if (!inside(spec, item.place, item.size)) {
      return false;
    }
    const UnitBox box = unitBox(item.place, item.size);
    return std::ranges::none_of(items, [&](const GridItem& other) {
      return other.id != item.id && overlaps(box, unitBox(other.place, other.size));
    });
  }

} // namespace desktop_widgets
