#include "widgets/widget_grid.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <limits>
#include <utility>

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

    // Candidates are visited by row, column, quarter, so the first of equally near places wins.
    template <typename Predicate>
    std::optional<GridPlace>
    nearest(const GridSpec& spec, const GridSpan& size, double centreX, double centreY, Predicate accepts) {
      std::optional<GridPlace> best;
      double bestDistance = std::numeric_limits<double>::infinity();
      const Range columns = columnsFor(spec, size);
      const Range rows = rowsFor(spec, size);
      for (int row = rows.first; row <= rows.last; ++row) {
        for (int column = columns.first; column <= columns.last; ++column) {
          for (int quarter = 0; quarter < quarterCount(size); ++quarter) {
            const GridPlace place{column, row, quarter};
            const UnitBox box = unitBox(place, size);
            const double dx = box.x + box.width / 2.0 - centreX;
            const double dy = box.y + box.height / 2.0 - centreY;
            const double distance = dx * dx + dy * dy;
            if (distance < bestDistance && accepts(place)) {
              best = place;
              bestDistance = distance;
            }
          }
        }
      }
      return best;
    }

    template <typename Predicate>
    std::optional<GridPlace>
    nearestTo(const GridSpec& spec, const GridSpan& size, const GridPlace& wanted, Predicate accepts) {
      const UnitBox box = unitBox(wanted, size);
      return nearest(spec, size, box.x + box.width / 2.0, box.y + box.height / 2.0, accepts);
    }

    bool relocate(
        const GridSpec& spec, std::vector<GridItem>& items, std::string_view id, const GridSpan& size,
        const GridPlace& wanted
    ) {
      const auto item = std::ranges::find(items, id, &GridItem::id);
      if (item == items.end()) {
        return false;
      }
      GridItem moved = *item;
      moved.size = size;
      moved.home.reset();
      const auto place = nearestTo(spec, size, placeFor(spec, wanted, item->size, size), [&](const GridPlace& candidate) {
        moved.place = candidate;
        return fits(spec, items, moved);
      });
      if (!place) {
        return false;
      }
      moved.place = *place;
      *item = std::move(moved);
      return true;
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

  GridSpan freeRoom(const GridSpec& spec) {
    GridSpan room{
        stepsAcross(spec.columns) + 2 * stepsOutside(spec.originX, spec.scale),
        stepsAcross(spec.rows) + 2 * stepsOutside(spec.originY, spec.scale)
    };
    room.fine = true;
    return room;
  }

  GridPlace placeFor(const GridSpec& spec, const GridPlace& place, const GridSpan& from, const GridSpan& to) {
    if (from == to || (!to.fine && !from.fine)) {
      return place;
    }
    const UnitBox box = unitBox(place, from);
    const auto round = [](int at, int step) {
      return static_cast<int>(std::lround(static_cast<double>(at) / static_cast<double>(step)));
    };
    if (!to.fine) {
      return {std::max(0, round(box.x, kPitch)), std::max(0, round(box.y, kPitch))};
    }
    const int width = to.columns * kFineStep;
    // Twice the box's middle, in thirds of the grid.
    const int middle = 3 * (2 * box.x + box.width);
    const int across = 2 * (spec.columns * kPitch - kGap);
    const int x = middle < across ? box.x : middle > 2 * across ? box.x + box.width - width : box.x + (box.width - width) / 2;
    return {round(x, kFineStep), round(box.y, kFineStep)};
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
    return nearest(spec, size, wantedX, wantedY, [](const GridPlace&) { return true; });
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

  std::optional<GridPlace>
  nearestFree(const GridSpec& spec, std::span<const GridItem> items, GridSpan size, const GridPlace& wanted) {
    return nearestTo(spec, size, wanted, [&](const GridPlace& candidate) {
      const UnitBox box = unitBox(candidate, size);
      return std::ranges::none_of(items, [&](const GridItem& other) {
        return overlaps(box, unitBox(other.place, other.size));
      });
    });
  }

  bool move(const GridSpec& spec, std::vector<GridItem>& items, std::string_view id, const GridPlace& wanted) {
    const auto item = std::ranges::find(items, id, &GridItem::id);
    return item != items.end() && relocate(spec, items, id, item->size, wanted);
  }

  bool resize(const GridSpec& spec, std::vector<GridItem>& items, std::string_view id, GridSpan size) {
    const auto item = std::ranges::find(items, id, &GridItem::id);
    return item != items.end() && relocate(spec, items, id, size, item->place);
  }

  void refit(const GridSpec& spec, std::vector<GridItem>& items, std::vector<GridItem>& waiting) {
    const std::size_t shownCount = items.size();
    std::vector<GridItem> all = std::move(items);
    std::ranges::move(waiting, std::back_inserter(all));
    std::vector<GridItem> seated;
    seated.reserve(all.size());
    std::vector<bool> done(all.size(), false);

    const auto seat = [&](std::size_t index, const GridPlace& place) {
      GridItem candidate = all[index];
      candidate.place = place;
      if (!fits(spec, seated, candidate)) {
        return false;
      }
      all[index].place = place;
      seated.push_back(std::move(candidate));
      done[index] = true;
      return true;
    };

    for (std::size_t i = 0; i < all.size(); ++i) {
      if (!all[i].home) {
        seat(i, all[i].place);
      }
    }
    for (std::size_t i = 0; i < all.size(); ++i) {
      if (all[i].home && seat(i, *all[i].home)) {
        all[i].home.reset();
      }
    }
    // Only shown items have a current place; a waiting one goes to the place nearest its home.
    for (std::size_t i = 0; i < shownCount; ++i) {
      if (!done[i] && all[i].home) {
        seat(i, all[i].place);
      }
    }
    for (std::size_t i = 0; i < all.size(); ++i) {
      if (done[i]) {
        continue;
      }
      all[i].home = all[i].home.value_or(all[i].place);
      if (const auto place = nearestFree(spec, seated, all[i].size, *all[i].home)) {
        seat(i, *place);
      }
    }

    items.clear();
    waiting.clear();
    for (std::size_t i = 0; i < all.size(); ++i) {
      (done[i] ? items : waiting).push_back(std::move(all[i]));
    }
  }

} // namespace desktop_widgets
