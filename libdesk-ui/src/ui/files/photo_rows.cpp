#include "ui/files/photo_rows.h"

#include <algorithm>
#include <cmath>

namespace {
  constexpr float kNarrowest = 0.56F; // a phone's portrait photo, 9:16
  constexpr float kWidest = 2.4F;
}

float photoRowAspect(float aspect) { return std::isfinite(aspect) && aspect > 0.0F ? std::clamp(aspect, kNarrowest, kWidest) : 1.5F; }

PhotoRows layoutPhotoRows(std::span<const float> aspects, std::span<const std::size_t> starts, const PhotoRowsMetrics& m) {
  PhotoRows out;
  if (aspects.empty() || m.width <= 0.0F || m.height <= 0.0F) {
    return out;
  }
  out.rows.reserve(aspects.size() / 4 + starts.size());
  out.sections.reserve(starts.size());
  float y = 0.0F;
  for (std::size_t s = 0; s < std::max<std::size_t>(1, starts.size()); ++s) {
    const std::size_t begin = starts.empty() ? 0 : starts[s];
    const std::size_t end = s + 1 < starts.size() ? starts[s + 1] : aspects.size();
    y += s > 0 ? m.space : 0.0F;
    out.sections.push_back(y);
    y += m.header;
    std::size_t first = begin;
    while (first < end) {
      // Photos join the row until it is full; the last one goes to the next row where that keeps the height closer.
      std::size_t next = first;
      float sum = 0.0F;
      float height = m.height;
      bool full = false;
      const auto fitted = [&](float shapes, std::size_t count) {
        return (m.width - m.gap * static_cast<float>(count - 1)) / shapes;
      };
      while (next < end && !full) {
        const float with = sum + photoRowAspect(aspects[next]);
        const float h = fitted(with, next - first + 1);
        if (h <= m.height) {
          const float without = next > first ? fitted(sum, next - first) : 0.0F;
          full = true;
          if (next > first && without / m.height < m.height / std::max(1.0F, h)) {
            height = without;
            break;
          }
          height = h;
        }
        sum = with;
        ++next;
      }
      out.rows.push_back({.first = first, .count = next - first, .y = y, .height = height});
      y += height + m.gap;
      first = next;
    }
  }
  out.height = std::max(0.0F, y - m.gap);
  return out;
}

std::size_t photoRowAt(const PhotoRows& rows, float y) {
  const auto it = std::ranges::upper_bound(rows.rows, y, {}, &PhotoRow::y);
  return it == rows.rows.begin() ? 0 : static_cast<std::size_t>(it - rows.rows.begin()) - 1;
}
