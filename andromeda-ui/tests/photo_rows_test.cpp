// The photo library's rows: every photo in its own shape, full rows as wide as the view.
#include "tests/test_main.h"
#include "ui/files/photo_rows.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <vector>

namespace {
  int failures = 0;
  void check(bool ok, const char* what) {
    if (!ok) {
      ++failures;
      std::fprintf(stderr, "photo_rows: %s\n", what);
    }
  }

  constexpr PhotoRowsMetrics kMetrics{.width = 1000.0F, .height = 144.0F, .gap = 4.0F, .header = 32.0F, .space = 16.0F};

  float rowWidth(const PhotoRow& row, const std::vector<float>& aspects) {
    float width = -kMetrics.gap;
    for (std::size_t i = row.first; i < row.first + row.count; ++i) {
      width += photoRowAspect(aspects[i]) * row.height + kMetrics.gap;
    }
    return width;
  }
} // namespace

TEST_MAIN(photo_rows) {
  std::vector<float> aspects;
  for (int i = 0; i < 100; ++i) {
    aspects.push_back(i % 7 == 0 ? 0.75F : i % 11 == 0 ? 6.0F : i % 13 == 0 ? 0.2F : 1.5F);
  }
  const std::vector<std::size_t> starts{0, 1, 40, 41};
  const PhotoRows rows = layoutPhotoRows(aspects, starts, kMetrics);

  std::size_t next = 0;
  float bottom = 0.0F;
  for (std::size_t r = 0; r < rows.rows.size(); ++r) {
    const PhotoRow& row = rows.rows[r];
    check(row.first == next && row.count > 0, "every photo is in one row, in order");
    next = row.first + row.count;
    check(row.y >= bottom, "rows do not overlap");
    bottom = row.y + row.height;
    const float width = rowWidth(row, aspects);
    check(width <= kMetrics.width + 0.5F, "a row stays inside the view");
    const bool endsSection = next == aspects.size() || std::ranges::contains(starts, next);
    if (!endsSection) {
      check(std::abs(width - kMetrics.width) < 0.5F, "a full row is as wide as the view");
      check(row.height > kMetrics.height * 0.6F && row.height < kMetrics.height * 1.5F, "and about as tall as asked for");
    }
    check(photoRowAt(rows, row.y + 1.0F) == r, "a position finds its row");
  }
  check(next == aspects.size(), "no photo is left out");
  check(rows.sections.size() == starts.size() && std::ranges::is_sorted(rows.sections), "each section has its heading");
  for (std::size_t i = 0; i < starts.size(); ++i) {
    const auto row = std::ranges::find(rows.rows, starts[i], &PhotoRow::first);
    check(row != rows.rows.end() && std::abs(row->y - rows.sections[i] - kMetrics.header) < 0.5F, "a section starts a row under its heading");
  }
  check(rows.height >= bottom, "the page holds every row");

  check(layoutPhotoRows({}, {}, kMetrics).rows.empty(), "no photos, no rows");
  // Narrower than one photo: still one per row, inside the view.
  PhotoRowsMetrics narrow = kMetrics;
  narrow.width = 60.0F;
  for (const PhotoRow& row : layoutPhotoRows(aspects, starts, narrow).rows) {
    check(row.count == 1 && row.height > 0.0F && photoRowAspect(aspects[row.first]) * row.height <= narrow.width + 0.5F, "a narrow view holds one photo a row");
  }
  return failures == 0 ? 0 : 1;
}
