#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace desktop_widgets {

  enum class WidgetSize : std::uint8_t { Mini, Small, Medium, Large };

  // The cells an item takes: a named size, or a footprint of its own (a clock).
  struct GridSpan {
    int columns = 1;
    int rows = 1;
    // A mini: one quarter of a cell.
    bool quarter = false;

    constexpr GridSpan() = default;
    constexpr GridSpan(int columnCount, int rowCount) : columns(columnCount), rows(rowCount) {}
    constexpr GridSpan(WidgetSize size) // NOLINT(google-explicit-constructor): a named size is its span.
        : columns(size == WidgetSize::Medium || size == WidgetSize::Large ? 2 : 1),
          rows(size == WidgetSize::Large ? 2 : 1), quarter(size == WidgetSize::Mini) {}

    bool operator==(const GridSpan&) const = default;
  };

  // The named size with this span, if it is one.
  [[nodiscard]] std::optional<WidgetSize> namedSize(const GridSpan& span);

  // The origin is relative to the usable area's top-left corner.
  struct GridSpec {
    int columns = 1;
    int rows = 1;
    float originX = 0.0F;
    float originY = 0.0F;
    float scale = 1.0F;
  };

  // A mini's quarter is 0 top left, 1 top right, 2 bottom left, 3 bottom right.
  struct GridPlace {
    int column = 0;
    int row = 0;
    int quarter = 0;

    bool operator==(const GridPlace&) const = default;
  };

  struct GridItem {
    std::string id;
    GridSpan size;
    GridPlace place;
    // Where the user put an item that a refit had to relocate.
    std::optional<GridPlace> home = std::nullopt;

    bool operator==(const GridItem&) const = default;
  };

  struct WidgetBox {
    float x = 0.0F;
    float y = 0.0F;
    float width = 0.0F;
    float height = 0.0F;
  };

  [[nodiscard]] GridSpec gridFor(float width, float height, float margin, float scale);
  [[nodiscard]] WidgetBox boxOf(const GridSpec& spec, const GridPlace& place, GridSpan size);
  // (x, y) is the wanted box centre.
  [[nodiscard]] std::optional<GridPlace> placeAt(const GridSpec& spec, float x, float y, GridSpan size);
  [[nodiscard]] bool fits(const GridSpec& spec, std::span<const GridItem> items, const GridItem& item);
  [[nodiscard]] std::optional<GridPlace>
  nearestFree(const GridSpec& spec, std::span<const GridItem> items, GridSpan size, const GridPlace& wanted);
  bool move(const GridSpec& spec, std::vector<GridItem>& items, std::string_view id, const GridPlace& wanted);
  bool resize(const GridSpec& spec, std::vector<GridItem>& items, std::string_view id, GridSpan size);
  void refit(const GridSpec& spec, std::vector<GridItem>& items, std::vector<GridItem>& waiting);

} // namespace desktop_widgets
