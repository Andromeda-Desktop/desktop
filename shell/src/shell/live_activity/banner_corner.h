#pragma once

#include <algorithm>
#include <cstdint>
#include <span>

// Where an arriving notification stands: the trailing corner on the bar's side, 8 from the bar and from the screen's
// end, clear of what already stands in that corner (a wide or tall dock, the screenshot preview, a recording's trim
// card). All lengths are logical px of the output.
namespace banner_corner {

  struct Rect {
    float x = 0.0F;
    float y = 0.0F;
    float w = 0.0F;
    float h = 0.0F;
  };

  struct Size {
    float w = 0.0F;
    float h = 0.0F;
  };

  // The card's distance from the top or bottom edge, and from the trailing one.
  struct Place {
    float edge = 0.0F;
    float end = 0.0F;
    bool bottom = false;
    bool operator==(const Place&) const = default;
  };

  // What stands there already, and the edge it stands on: the card goes past it, away from that edge.
  enum class Edge : std::uint8_t { Top, Bottom, End };
  struct Taken {
    Rect rect;
    Edge edge = Edge::Bottom;
    bool passing = false; // a card that comes and goes, and opens past a banner that was there first
  };

  [[nodiscard]] constexpr Rect rectAt(const Place& at, Size card, Size output) noexcept {
    return {
        .x = output.w - at.end - card.w,
        .y = at.bottom ? output.h - at.edge - card.h : at.edge,
        .w = card.w,
        .h = card.h,
    };
  }

  // Closer than `gap` counts as covering.
  [[nodiscard]] constexpr bool covers(const Rect& a, const Rect& b, float gap) noexcept {
    return a.x < b.x + b.w + gap && b.x < a.x + a.w + gap && a.y < b.y + b.h + gap && b.y < a.y + a.h + gap;
  }

  // `card` is the largest the card can get, so the place holds for whatever notification comes next.
  [[nodiscard]] constexpr Place clearOf(Place at, Size card, Size output, float gap, std::span<const Taken> taken) noexcept {
    const Place wanted = at;
    // Each step past one can meet the next; every step goes further in, so one round for each is enough.
    for (std::size_t round = 0; round < taken.size(); ++round) {
      bool moved = false;
      for (const Taken& t : taken) {
        if (t.rect.w <= 0.0F || t.rect.h <= 0.0F || !covers(rectAt(at, card, output), t.rect, gap)) {
          continue;
        }
        if (t.edge == Edge::End) {
          at.end = output.w - t.rect.x + gap;
        } else if ((t.edge == Edge::Bottom) == at.bottom) {
          at.edge = (at.bottom ? output.h - t.rect.y : t.rect.y + t.rect.h) + gap;
        } else {
          continue;
        }
        moved = true;
      }
      if (!moved) {
        break;
      }
    }
    // On a screen too small to go past it, the corner is still the best place.
    const Rect r = rectAt(at, card, output);
    return r.x >= 0.0F && r.y >= 0.0F && r.y + r.h <= output.h ? at : wanted;
  }

} // namespace banner_corner
