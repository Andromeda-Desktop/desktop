#pragma once

#include <cstddef>
#include <functional>
#include <span>
#include <vector>

// Rows of photos in their own shapes, each row as wide as the view: the photos of one day stand side by side at one
// height, and the last row of a day keeps the usual height and ends early.
struct PhotoRow {
  std::size_t first = 0; // item index
  std::size_t count = 0;
  float y = 0.0F;
  float height = 0.0F;
};

struct PhotoRowsMetrics {
  float width = 0.0F;  // of the rows
  float height = 0.0F; // of a row, about
  float gap = 0.0F;    // between photos and between rows
  float header = 0.0F; // above the first row of each section
  float space = 0.0F;  // more above every section but the first
};

struct PhotoRows {
  std::vector<PhotoRow> rows;
  std::vector<float> sections; // y of each section's header
  float height = 0.0F;
};

// The shape a photo has in its row: panoramas and long screenshots are cut to it.
[[nodiscard]] float photoRowAspect(float aspect);

// `starts`: the first item of each section, ascending, starts[0] = 0.
[[nodiscard]] PhotoRows layoutPhotoRows(std::span<const float> aspects, std::span<const std::size_t> starts,
                                        const PhotoRowsMetrics& metrics);

// The row at or above `y`; rows.size() when there are none.
[[nodiscard]] std::size_t photoRowAt(const PhotoRows& rows, float y);
