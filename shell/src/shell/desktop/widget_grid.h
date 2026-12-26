#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace desktop_widgets {

  enum class WidgetSize : std::uint8_t { Mini, Small, Medium, Large };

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
    WidgetSize size = WidgetSize::Small;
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
  [[nodiscard]] WidgetBox boxOf(const GridSpec& spec, const GridPlace& place, WidgetSize size);
  // (x, y) is the wanted box centre.
  [[nodiscard]] std::optional<GridPlace> placeAt(const GridSpec& spec, float x, float y, WidgetSize size);
  [[nodiscard]] bool fits(const GridSpec& spec, std::span<const GridItem> items, const GridItem& item);
  [[nodiscard]] std::optional<GridPlace>
  nearestFree(const GridSpec& spec, std::span<const GridItem> items, WidgetSize size, const GridPlace& wanted);
  bool move(const GridSpec& spec, std::vector<GridItem>& items, std::string_view id, const GridPlace& wanted);
  bool resize(const GridSpec& spec, std::vector<GridItem>& items, std::string_view id, WidgetSize size);
  void refit(const GridSpec& spec, std::vector<GridItem>& items, std::vector<GridItem>& waiting);

} // namespace desktop_widgets
