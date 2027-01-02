#include "shell/auth/glass_group.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <ranges>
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
  std::vector<const GlassCoverage*> masks;
  for (Piece& piece : m_pieces) {
    if (GlassCoverage mask = piece.part.clock->clockGlassMask(renderer); mask != piece.mask) {
      piece.mask.x = mask.x;
      piece.mask.y = mask.y;
      // What only moved keeps its shape.
      if (piece.shape && mask == piece.mask) {
        piece.shape->x = mask.x;
        piece.shape->y = mask.y;
      } else {
        piece.mask = std::move(mask);
        piece.shape.reset();
      }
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
GlassGroup::front(const ClockBackdrop& backdrop, const GlassCoverage& coverage) {
  std::vector<std::uint8_t> whole;
  bool waits = false;
  for (Piece& piece : m_pieces) {
    piece.fronted = false;
    if (piece.part.front == nullptr || !piece.part.behind) {
      continue;
    }
    const auto front = piece.part.front->front(backdrop, piece.mask);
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

bool GlassGroup::setCards(std::vector<Card> cards) {
  const AuthRect glass{
      static_cast<float>(m_box.x), static_cast<float>(m_box.y), static_cast<float>(m_box.width),
      static_cast<float>(m_box.height)
  };
  const auto over = [&glass](const Card& card) { return card.box.meets(glass); };
  const bool changed =
      !std::ranges::equal(cards | std::views::filter(over), m_cards | std::views::filter(over));
  m_cards = std::move(cards);
  return changed;
}

bool GlassGroup::cover(
    const GlassCoverage& mask, int across, int down, const std::vector<std::uint8_t>& front,
    std::vector<std::uint8_t>& out
) const {
  if (m_cards.empty() || mask.width <= 0 || mask.height <= 0) {
    return false;
  }
  const float sx = static_cast<float>(across) / static_cast<float>(mask.width);
  const float sy = static_cast<float>(down) / static_cast<float>(mask.height);
  const AuthRect whole{
      static_cast<float>(mask.x), static_cast<float>(mask.y), static_cast<float>(mask.width),
      static_cast<float>(mask.height)
  };
  const auto index = [across](int x, int y) {
    return (static_cast<std::size_t>(y) * static_cast<std::size_t>(across)) + static_cast<std::size_t>(x);
  };
  // How far in from its sides a card starts at a height, for its round corners; nullopt: above or below it.
  const auto inset = [](const Card& card, float y) -> std::optional<float> {
    if (y < card.box.y || y >= card.box.bottom()) {
      return std::nullopt;
    }
    const float r = std::min({card.radius, card.box.w * 0.5F, card.box.h * 0.5F});
    const float off = std::max({card.box.y + r - y, y - (card.box.bottom() - r), 0.0F});
    return r - std::sqrt(std::max(0.0F, (r * r) - (off * off)));
  };
  bool covered = false;
  for (const Card& card : m_cards) {
    // Between the parts too: the compositor does not look there for the picture behind the glass.
    if (!card.box.meets(whole)) {
      continue;
    }
    if (!std::exchange(covered, true)) {
      out = front;
      out.resize(static_cast<std::size_t>(across) * static_cast<std::size_t>(down), 0);
    }
    const int top = std::max(0, static_cast<int>(std::floor((card.box.y - whole.y) * sy)));
    const int bottom = std::min(down, static_cast<int>(std::ceil((card.box.bottom() - whole.y) * sy)));
    for (int y = top; y < bottom; ++y) {
      const auto in = inset(card, whole.y + ((static_cast<float>(y) + 0.5F) / sy));
      if (!in) {
        continue;
      }
      const float from = (card.box.x + *in - whole.x) * sx;
      const float to = (card.box.right() - *in - whole.x) * sx;
      const int last = std::min(across, static_cast<int>(std::ceil(to)));
      for (int x = std::max(0, static_cast<int>(std::floor(from))); x < last; ++x) {
        const auto left = static_cast<float>(x);
        const float share = std::clamp(std::min(left + 1.0F, to) - std::max(left, from), 0.0F, 1.0F);
        std::uint8_t& point = out[index(x, y)];
        point = std::max(point, static_cast<std::uint8_t>(std::lround(share * 255.0F)));
      }
    }
  }
  if (!covered) {
    return false;
  }
  // A text over a card keeps its letters there.
  for (std::size_t i = 0; i < m_pieces.size(); ++i) {
    const GlassCoverage& piece = m_pieces[i].mask;
    if (piece.alpha.empty() || std::ranges::none_of(m_cards, [&](const Card& card) { return card.parts <= i; })) {
      continue;
    }
    const auto within = [](int at, int start, int size, int points) {
      return std::clamp(
          static_cast<int>(static_cast<std::int64_t>(at - start) * points / size), 0, points
      );
    };
    const int right = within(piece.x + piece.width, mask.x, mask.width, across);
    const int bottom = within(piece.y + piece.height, mask.y, mask.height, down);
    for (int y = within(piece.y, mask.y, mask.height, down); y < bottom; ++y) {
      const float atY = static_cast<float>(mask.y) + ((static_cast<float>(y) + 0.5F) / sy);
      const int row = static_cast<int>(
          (atY - static_cast<float>(piece.y)) * static_cast<float>(piece.pixelHeight) / static_cast<float>(piece.height)
      );
      for (int x = within(piece.x, mask.x, mask.width, across); x < right; ++x) {
        const float atX = static_cast<float>(mask.x) + ((static_cast<float>(x) + 0.5F) / sx);
        const int column = static_cast<int>(
            (atX - static_cast<float>(piece.x)) * static_cast<float>(piece.pixelWidth) / static_cast<float>(piece.width)
        );
        if (row < 0 || row >= piece.pixelHeight || column < 0 || column >= piece.pixelWidth
            || piece.alpha[(static_cast<std::size_t>(row) * static_cast<std::size_t>(piece.pixelWidth))
                           + static_cast<std::size_t>(column)] == 0) {
          continue;
        }
        const bool under = std::ranges::any_of(m_cards, [&](const Card& card) {
          const auto in = i < card.parts ? inset(card, atY) : std::nullopt;
          return in && atX >= card.box.x + *in && atX < card.box.right() - *in;
        });
        if (!under) {
          out[index(x, y)] = front.empty() ? std::uint8_t{0} : front[index(x, y)];
        }
      }
    }
  }
  return true;
}
