#include "render/backend/draw_batches.h"

#include <algorithm>
#include <array>

namespace {
  constexpr std::size_t kFloatsPerVertex = 8; // x, y first
  constexpr std::size_t kFloatsPerFill = 6 * kFloatsPerVertex;

  DamageRect overlap(const DamageRect& a, const DamageRect& b) {
    return {std::max(a.x0, b.x0), std::max(a.y0, b.y0), std::min(a.x1, b.x1), std::min(a.y1, b.y1)};
  }

  bool under(const DrawBatches::Batch& batch, const DamageRect& area) {
    return batch.bounds.overlaps(area)
        && std::any_of(batch.areas.rbegin(), batch.areas.rend(), [&](const DrawBatches::Area& a) {
             return a.box.overlaps(area) && !a.hole.contains(area);
           });
  }
} // namespace

std::vector<float>& DrawBatches::add(Kind kind, TextureId texture, const Area& area) {
  const std::size_t oldest = m_count > kLookback ? m_count - kLookback : 0;
  for (std::size_t i = m_count; i-- > oldest;) {
    Batch& batch = m_batches[i];
    if (batch.kind == kind && batch.texture == texture && batch.areas.size() < kMaxAreas) {
      batch.areas.push_back(area);
      batch.bounds = uniteRects(batch.bounds, area.box);
      return batch.vertices;
    }
    if (under(batch, area.box)) {
      break;
    }
  }
  if (m_count == m_batches.size()) {
    m_batches.emplace_back();
  }
  Batch& batch = m_batches[m_count++];
  batch.kind = kind;
  batch.texture = texture;
  batch.areas.push_back(area);
  batch.bounds = area.box;
  return batch.vertices;
}

std::size_t DrawBatches::countUnder(const DamageRect& area) const noexcept {
  for (std::size_t i = m_count; i-- > 0;) {
    if (under(m_batches[i], area)) {
      return i + 1;
    }
  }
  return 0;
}

bool DrawBatches::uses(TextureId texture) const noexcept {
  return std::ranges::any_of(batches(), [&](const Batch& b) { return b.kind != Kind::Rects && b.texture == texture; });
}

void DrawBatches::addCover(const DamageRect& box) {
  if (box.area() < kMinHidden
      || std::ranges::any_of(m_covers, [&](const DamageRect& cover) { return cover.contains(box); })) {
    return;
  }
  if (m_covers.size() < kMaxCovers) {
    m_covers.push_back(box);
    return;
  }
  const auto smallest = std::ranges::min_element(m_covers, {}, &DamageRect::area);
  if (smallest->area() < box.area()) {
    *smallest = box;
  }
}

void DrawBatches::cutFills(Batch& batch) {
  // From the last draw to the first, so the parts are in reverse paint order.
  m_parts.clear();
  bool cut = false;
  for (std::size_t draw = batch.areas.size(); draw-- > 0;) {
    const DamageRect box = batch.areas[draw].box;
    const std::size_t first = m_parts.size();
    m_parts.push_back({box, draw});
    for (const DamageRect& cover : m_covers) {
      for (std::size_t i = m_parts.size(); i-- > first;) {
        const DamageRect part = m_parts[i].box;
        const DamageRect hidden = overlap(part, cover);
        if (hidden.area() < kMinHidden && !cover.contains(part)) {
          continue;
        }
        cut = true;
        m_parts[i] = m_parts.back();
        m_parts.pop_back();
        for (const DamageRect& rest :
             {DamageRect{part.x0, part.y0, part.x1, hidden.y0}, DamageRect{part.x0, hidden.y0, hidden.x0, hidden.y1},
              DamageRect{hidden.x1, hidden.y0, part.x1, hidden.y1}, DamageRect{part.x0, hidden.y1, part.x1, part.y1}}) {
          if (!rest.empty()) {
            m_parts.push_back({rest, draw});
          }
        }
      }
    }
    if (batch.kind == Kind::Opaque) {
      addCover(box);
    }
  }
  if (!cut) {
    return;
  }
  m_cutVertices.clear();
  std::vector<Area> areas;
  areas.reserve(m_parts.size());
  for (std::size_t i = m_parts.size(); i-- > 0;) {
    const auto& [box, draw] = m_parts[i];
    const DamageRect& whole = batch.areas[draw].box;
    const float* from = batch.vertices.data() + draw * kFloatsPerFill;
    const float* to = from + 5 * kFloatsPerVertex; // the opposite corner
    const float sx = (to[0] - from[0]) / (whole.x1 - whole.x0);
    const float sy = (to[1] - from[1]) / (whole.y1 - whole.y0);
    const float x0 = from[0] + (box.x0 - whole.x0) * sx;
    const float x1 = from[0] + (box.x1 - whole.x0) * sx;
    const float y0 = from[1] + (box.y0 - whole.y0) * sy;
    const float y1 = from[1] + (box.y1 - whole.y0) * sy;
    const std::array<std::array<float, 2>, 6> corners{{{x0, y0}, {x1, y0}, {x0, y1}, {x0, y1}, {x1, y0}, {x1, y1}}};
    for (const auto& corner : corners) {
      m_cutVertices.insert(m_cutVertices.end(), corner.begin(), corner.end());
      m_cutVertices.insert(m_cutVertices.end(), from + 2, from + kFloatsPerVertex);
    }
    areas.push_back({.box = box, .hole = {}});
  }
  std::swap(batch.vertices, m_cutVertices);
  std::swap(batch.areas, areas);
}

std::size_t DrawBatches::cutHidden(std::size_t count) {
  m_covers.clear();
  std::size_t left = count;
  for (std::size_t i = count; i-- > 0;) {
    Batch& batch = m_batches[i];
    if (batch.kind == Kind::Color || batch.kind == Kind::Opaque) {
      cutFills(batch);
    } else if (std::ranges::any_of(m_covers, [&](const DamageRect& cover) { return cover.contains(batch.bounds); })) {
      batch.areas.clear();
    }
    if (batch.areas.empty()) {
      batch.vertices.clear();
      std::rotate(
          m_batches.begin() + static_cast<std::ptrdiff_t>(i), m_batches.begin() + static_cast<std::ptrdiff_t>(i) + 1,
          m_batches.begin() + static_cast<std::ptrdiff_t>(m_count)
      );
      --m_count;
      --left;
    }
  }
  return left;
}

void DrawBatches::drop(std::size_t count) {
  for (std::size_t i = 0; i < count; ++i) {
    m_batches[i].vertices.clear();
    m_batches[i].areas.clear();
  }
  std::rotate(
      m_batches.begin(), m_batches.begin() + static_cast<std::ptrdiff_t>(count),
      m_batches.begin() + static_cast<std::ptrdiff_t>(m_count)
  );
  m_count -= count;
}

void DrawBatches::releaseMemory() noexcept {
  if (m_count != 0) {
    return;
  }
  std::vector<Batch>{}.swap(m_batches);
  std::vector<DamageRect>{}.swap(m_covers);
  std::vector<Part>{}.swap(m_parts);
  std::vector<float>{}.swap(m_cutVertices);
}
