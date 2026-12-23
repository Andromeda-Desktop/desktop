#include "shell/desktop/widget_grid.h"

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
    constexpr int kWide = kPitch + kCell;

    struct Shape {
      int columns;
      int rows;
      int width;
      int height;
    };

    Shape shapeOf(WidgetSize size) {
      switch (size) {
      case WidgetSize::Mini:
        return {1, 1, kMini, kMini};
      case WidgetSize::Small:
        return {1, 1, kCell, kCell};
      case WidgetSize::Medium:
        return {2, 1, kWide, kCell};
      case WidgetSize::Large:
        return {2, 2, kWide, kWide};
      }
      std::unreachable();
    }

    int quarterCount(WidgetSize size) {
      switch (size) {
      case WidgetSize::Mini:
        return 4;
      case WidgetSize::Small:
      case WidgetSize::Medium:
      case WidgetSize::Large:
        return 1;
      }
      std::unreachable();
    }

    struct UnitBox {
      int x;
      int y;
      int width;
      int height;
    };

    UnitBox unitBox(const GridPlace& place, WidgetSize size) {
      const Shape shape = shapeOf(size);
      const int quarter = quarterCount(size) > 1 ? place.quarter : 0;
      return {
          place.column * kPitch + (quarter % 2) * (kMini + kGap),
          place.row * kPitch + (quarter / 2) * (kMini + kGap),
          shape.width,
          shape.height,
      };
    }

    bool inside(const GridSpec& spec, const GridPlace& place, WidgetSize size) {
      const Shape shape = shapeOf(size);
      const bool quarterValid = quarterCount(size) == 1 || (place.quarter >= 0 && place.quarter < quarterCount(size));
      return quarterValid
          && place.column >= 0
          && place.row >= 0
          && place.column <= spec.columns - shape.columns
          && place.row <= spec.rows - shape.rows;
    }

    bool overlaps(const UnitBox& a, const UnitBox& b) {
      return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height;
    }

    // Candidates are visited by row, column, quarter, so the first of equally near places wins.
    template <typename Predicate>
    std::optional<GridPlace>
    nearest(const GridSpec& spec, WidgetSize size, double centreX, double centreY, Predicate accepts) {
      std::optional<GridPlace> best;
      double bestDistance = std::numeric_limits<double>::infinity();
      for (int row = 0; row < spec.rows; ++row) {
        for (int column = 0; column < spec.columns; ++column) {
          for (int quarter = 0; quarter < quarterCount(size); ++quarter) {
            const GridPlace place{column, row, quarter};
            if (!inside(spec, place, size)) {
              continue;
            }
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
    nearestTo(const GridSpec& spec, WidgetSize size, const GridPlace& wanted, Predicate accepts) {
      const UnitBox box = unitBox(wanted, size);
      return nearest(spec, size, box.x + box.width / 2.0, box.y + box.height / 2.0, accepts);
    }

    bool relocate(
        const GridSpec& spec, std::vector<GridItem>& items, std::string_view id, WidgetSize size,
        const GridPlace& wanted
    ) {
      const auto item = std::ranges::find(items, id, &GridItem::id);
      if (item == items.end()) {
        return false;
      }
      GridItem moved = *item;
      moved.size = size;
      moved.home.reset();
      const auto place = nearestTo(spec, size, wanted, [&](const GridPlace& candidate) {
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

  WidgetBox boxOf(const GridSpec& spec, const GridPlace& place, WidgetSize size) {
    const UnitBox box = unitBox(place, size);
    return {
        spec.originX + static_cast<float>(box.x) * spec.scale,
        spec.originY + static_cast<float>(box.y) * spec.scale,
        static_cast<float>(box.width) * spec.scale,
        static_cast<float>(box.height) * spec.scale,
    };
  }

  std::optional<GridPlace> placeAt(const GridSpec& spec, float x, float y, WidgetSize size) {
    return nearest(spec, size, (x - spec.originX) / spec.scale, (y - spec.originY) / spec.scale, [](const GridPlace&) {
      return true;
    });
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
  nearestFree(const GridSpec& spec, std::span<const GridItem> items, WidgetSize size, const GridPlace& wanted) {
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

  bool resize(const GridSpec& spec, std::vector<GridItem>& items, std::string_view id, WidgetSize size) {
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
