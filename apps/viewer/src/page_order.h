#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace viewer {

  // Where pages stand in the Pages view, and the order they get. Pages are 0-based; a gap is before the page of its
  // number, the last one after them all.
  struct GridPlan {
    std::size_t count = 0;
    std::size_t columns = 1;
    float cellWidth = 0.0F;
    float cellHeight = 0.0F;
    float gapX = 0.0F;
    float rowHeight = 0.0F; // a cell with its number and the space under it
    float left = 0.0F;      // of the first column

    // As many columns as fit in `width`, in its middle.
    static GridPlan of(std::size_t count, float width, float cellWidth, float cellHeight, float gapX, float under);

    [[nodiscard]] std::size_t rows() const { return (count + columns - 1) / columns; }
    [[nodiscard]] float height() const { return static_cast<float>(rows()) * rowHeight; }
    [[nodiscard]] float x(std::size_t page) const { return left + static_cast<float>(page % columns) * (cellWidth + gapX); }
    [[nodiscard]] float y(std::size_t page) const { return static_cast<float>(page / columns) * rowHeight; }
    // The page whose cell this point is in.
    [[nodiscard]] std::optional<std::size_t> pageAt(float px, float py) const;
    // The gap nearest to it.
    [[nodiscard]] std::size_t gapAt(float px, float py) const;
    // Rows that show between two heights, both included.
    [[nodiscard]] std::pair<std::size_t, std::size_t> rowsIn(float top, float bottom) const;
  };

  using Order = std::vector<std::uint32_t>;

  // All pages, the chosen ones together at `gap`.
  [[nodiscard]] Order movedTo(std::size_t count, const std::vector<std::size_t>& chosen, std::size_t gap);
  [[nodiscard]] Order without(std::size_t count, const std::vector<std::size_t>& chosen);
  // Each chosen page twice, the second one after the last of them.
  [[nodiscard]] Order doubled(std::size_t count, const std::vector<std::size_t>& chosen);

  // The pages of one of the files a document is split into: the first, and the one after the last.
  using PageRange = std::pair<std::size_t, std::size_t>;
  // A file for every `each` pages; the last one has what is left.
  [[nodiscard]] std::vector<PageRange> splitEvery(std::size_t count, std::size_t each);
  // A new file starts at each of these pages, in any order. What is before the first of them is a file too.
  [[nodiscard]] std::vector<PageRange> splitAt(std::size_t count, std::vector<std::size_t> starts);

} // namespace viewer
