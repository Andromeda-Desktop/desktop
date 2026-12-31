#include "shell/auth/glass_group.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <utility>

namespace {

  // Where `part`'s first pixel lies in `whole`'s pixels, and how many of its columns and rows are inside.
  struct Spot {
    int x = 0;
    int y = 0;
    int across = 0;
    int down = 0;
  };

  Spot spotOf(const GlassCoverage& whole, const GlassCoverage& part) {
    const float scale = static_cast<float>(whole.pixelWidth) / static_cast<float>(std::max(whole.width, 1));
    const int x = static_cast<int>(std::lround(static_cast<float>(part.x - whole.x) * scale));
    const int y = static_cast<int>(std::lround(static_cast<float>(part.y - whole.y) * scale));
    return {x, y, std::min(part.pixelWidth, whole.pixelWidth - x), std::min(part.pixelHeight, whole.pixelHeight - y)};
  }

  // Calls `merge` with the index in the whole and in the part of every pixel they share.
  template <typename Merge> void eachShared(const GlassCoverage& whole, const GlassCoverage& part, Merge merge) {
    const Spot spot = spotOf(whole, part);
    for (int row = 0; row < spot.down; ++row) {
      const auto to = (static_cast<std::size_t>(spot.y + row) * static_cast<std::size_t>(whole.pixelWidth))
          + static_cast<std::size_t>(spot.x);
      const auto from = static_cast<std::size_t>(row) * static_cast<std::size_t>(part.pixelWidth);
      for (int column = 0; column < spot.across; ++column) {
        merge(to + static_cast<std::size_t>(column), from + static_cast<std::size_t>(column));
      }
    }
  }

} // namespace

GlassCoverage joinedCoverage(const std::vector<const GlassCoverage*>& parts) {
  int left = std::numeric_limits<int>::max();
  int top = std::numeric_limits<int>::max();
  int right = std::numeric_limits<int>::lowest();
  int bottom = std::numeric_limits<int>::lowest();
  float scale = 0.0F;
  std::size_t seen = 0;
  const GlassCoverage* only = nullptr;
  for (const GlassCoverage* part : parts) {
    if (part->alpha.empty() || part->width <= 0) {
      continue;
    }
    ++seen;
    only = part;
    left = std::min(left, part->x);
    top = std::min(top, part->y);
    right = std::max(right, part->x + part->width);
    bottom = std::max(bottom, part->y + part->height);
    scale = scale > 0.0F ? scale : static_cast<float>(part->pixelWidth) / static_cast<float>(part->width);
  }
  if (seen < 2) {
    return only != nullptr ? *only : GlassCoverage{};
  }
  GlassCoverage whole{.alpha = {}, .x = left, .y = top, .width = right - left, .height = bottom - top};
  whole.pixelWidth = static_cast<int>(std::ceil(static_cast<float>(whole.width) * scale));
  whole.pixelHeight = static_cast<int>(std::ceil(static_cast<float>(whole.height) * scale));
  whole.alpha.assign(static_cast<std::size_t>(whole.pixelWidth) * static_cast<std::size_t>(whole.pixelHeight), 0);
  for (const GlassCoverage* part : parts) {
    if (!part->alpha.empty() && part->width > 0) {
      layOver(whole, whole.alpha, *part, part->alpha);
    }
  }
  return whole;
}

void layOver(
    const GlassCoverage& whole, std::vector<std::uint8_t>& to, const GlassCoverage& part,
    const std::vector<std::uint8_t>& from
) {
  eachShared(whole, part, [&](std::size_t into, std::size_t out) { to[into] = std::max(to[into], from[out]); });
}

void GlassGroup::set(Part clock, std::vector<Part> texts) {
  texts.insert(texts.begin(), clock);
  // A part keeps its shape while it stays.
  std::vector<Piece> pieces;
  pieces.reserve(texts.size());
  for (const Part& part : texts) {
    const auto known = std::ranges::find(m_pieces, part, &Piece::part);
    pieces.push_back(known != m_pieces.end() ? std::move(*known) : Piece{.part = part, .mask = {}, .shape = {}});
  }
  m_pieces = std::move(pieces);
}

float GlassGroup::clockGlassOpacity() const noexcept {
  return m_pieces.empty() ? 1.0F : m_pieces.front().part.clock->clockGlassOpacity();
}

float GlassGroup::clockGlassFrost() const noexcept {
  const auto glass = std::ranges::find_if(m_pieces, [](const Piece& piece) { return !piece.mask.alpha.empty(); });
  return m_pieces.empty() ? 0.0F : (glass != m_pieces.end() ? *glass : m_pieces.front()).part.clock->clockGlassFrost();
}

GlassCoverage GlassGroup::clockGlassMask(Renderer& renderer) const {
  m_renderer = &renderer;
  std::vector<const GlassCoverage*> masks;
  for (Piece& piece : m_pieces) {
    if (GlassCoverage mask = piece.part.clock->clockGlassMask(renderer); mask != piece.mask) {
      piece.mask = std::move(mask);
      piece.shape.reset();
    }
    masks.push_back(&piece.mask);
  }
  GlassCoverage whole = joinedCoverage(masks);
  m_box = whole;
  m_box.alpha.clear();
  return whole;
}

GlassShape GlassGroup::clockGlassShape(const GlassCoverage& mask) const {
  if (mask.alpha.empty()) {
    return {};
  }
  const Piece* only = nullptr;
  std::size_t drawn = 0;
  for (Piece& piece : m_pieces) {
    if (piece.mask.alpha.empty()) {
      continue;
    }
    if (!piece.shape) {
      piece.shape = piece.part.clock->clockGlassShape(piece.mask);
    }
    ++drawn;
    only = &piece;
  }
  if (drawn < 2) {
    return only != nullptr ? *only->shape : GlassShape{};
  }
  // Clear, far from any outline.
  constexpr std::uint32_t kFar = 0x00008080U;
  GlassShape whole{
      .pixels = std::vector<std::uint32_t>(mask.alpha.size(), kFar),
      .pixelWidth = mask.pixelWidth,
      .pixelHeight = mask.pixelHeight,
      .x = mask.x,
      .y = mask.y,
      .width = mask.width,
      .height = mask.height,
  };
  // A pixel's upper half is how deep inside it lies: where two are near, it belongs to the nearer one.
  const auto depth = [](std::uint32_t pixel) { return (pixel >> 24U << 8U) | (pixel >> 16U & 0xFFU); };
  for (const Piece& piece : m_pieces) {
    if (piece.mask.alpha.empty() || piece.shape->pixels.size() != piece.mask.alpha.size()) {
      continue;
    }
    whole.spread = std::max(whole.spread, piece.shape->spread);
    whole.thickness = std::max(whole.thickness, piece.shape->thickness);
    eachShared(mask, piece.mask, [&](std::size_t into, std::size_t out) {
      if (depth(piece.shape->pixels[out]) > depth(whole.pixels[into])) {
        whole.pixels[into] = piece.shape->pixels[out];
      }
    });
  }
  return whole;
}

std::string GlassGroup::clockPlace() const {
  std::string place;
  for (const Piece& piece : m_pieces) {
    place += piece.part.clock->clockPlace() + "\n";
  }
  return place;
}

void GlassGroup::setClockGlassDrawn(bool drawn) {
  for (const Piece& piece : m_pieces) {
    piece.part.clock->setClockGlassDrawn(drawn && !piece.mask.alpha.empty());
  }
}

void GlassGroup::setClockGlassInk(glass::Ink ink, bool animate) {
  for (const Piece& piece : m_pieces) {
    piece.part.clock->setClockGlassInk(ink, animate);
  }
}

std::optional<std::vector<std::uint8_t>>
GlassGroup::front(const ClockBackdrop& backdrop, const GlassCoverage& coverage, const ClockFaces& /*faces*/) {
  std::vector<std::uint8_t> whole;
  bool waits = false;
  for (Piece& piece : m_pieces) {
    piece.fronted = false;
    if (piece.part.front == nullptr || !piece.part.behind) {
      continue;
    }
    const auto front = piece.part.front->front(
        backdrop, piece.mask,
        {.place = piece.part.clock->clockPlace(),
         .draw = [&] { return piece.part.clock->clockGlassFaces(*m_renderer); },
         .words = piece.part.clock->clockIsWords()}
    );
    if (!front) {
      waits = true;
      continue;
    }
    if (front->empty() || front->size() != piece.mask.alpha.size()) {
      continue;
    }
    if (whole.empty()) {
      whole.assign(coverage.alpha.size(), 0);
    }
    piece.fronted = true;
    layOver(coverage, whole, piece.mask, *front);
  }
  if (waits) {
    return std::nullopt;
  }
  return whole;
}

void GlassGroup::keepWhole(int across, int down, std::vector<std::uint8_t>& front) const {
  if (m_box.width <= 0 || m_box.height <= 0 || std::ranges::all_of(m_pieces, &Piece::fronted)) {
    return;
  }
  const auto at = [](int from, int start, int size, int points) {
    return std::clamp(
        static_cast<int>(static_cast<std::int64_t>(from - start) * points / size), 0, points
    );
  };
  for (const Piece& piece : m_pieces) {
    if (piece.fronted || piece.mask.alpha.empty()) {
      continue;
    }
    const int left = at(piece.mask.x, m_box.x, m_box.width, across);
    const int right = at(piece.mask.x + piece.mask.width, m_box.x, m_box.width, across);
    const int bottom = at(piece.mask.y + piece.mask.height, m_box.y, m_box.height, down);
    for (int y = at(piece.mask.y, m_box.y, m_box.height, down); y < bottom; ++y) {
      std::fill_n(front.begin() + static_cast<std::ptrdiff_t>(y) * across + left, right - left, std::uint8_t{0});
    }
  }
}
