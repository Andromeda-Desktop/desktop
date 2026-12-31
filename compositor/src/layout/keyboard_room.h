#pragma once

#include <array>
#include <cstdint>
#include <optional>

extern "C" {
#include <wlr/util/box.h>
}

namespace andromeda {

  // The place the on-screen keyboard takes from windows. Each one that makes room gives up only what the keyboard
  // covers: it keeps the largest part of its box above, below, left or right of it. Where that part is too small, as in
  // the middle of the screen, it keeps its box and the keyboard floats over it.
  class KeyboardRoom {
  public:
    // A window keeps at least this share of its box, and less only for a keyboard at the edge of it: the user wants the
    // keyboard out of the way there, and it can take half the height of a small screen.
    static constexpr double kShare = 0.5;
    static constexpr double kShareAtEdge = 0.3;

    enum class Sides : std::uint8_t { All, AboveBelow, LeftRight };

    KeyboardRoom() = default;
    // `taken` is the case with the space windows leave around it.
    explicit KeyboardRoom(const wlr_box& taken) : m_taken(taken) {}

    [[nodiscard]] bool empty() const { return m_taken.width <= 0 || m_taken.height <= 0; }
    [[nodiscard]] const wlr_box& taken() const { return m_taken; }

    // For boxes that end `pad` short of what they may fill, such as a tile inside its outer gap.
    [[nodiscard]] KeyboardRoom grown(int pad) const {
      return empty() ? KeyboardRoom()
                     : KeyboardRoom(
                           {.x = m_taken.x - pad,
                            .y = m_taken.y - pad,
                            .width = m_taken.width + 2 * pad,
                            .height = m_taken.height + 2 * pad}
                       );
    }

    // The part of `box` that is left, nullopt when none is large enough. A box the keyboard does not cover stays whole.
    [[nodiscard]] std::optional<wlr_box> part(const wlr_box& box, Sides sides = Sides::All) const {
      const int right = box.x + box.width;
      const int bottom = box.y + box.height;
      const int takenRight = m_taken.x + m_taken.width;
      const int takenBottom = m_taken.y + m_taken.height;
      if (empty() || m_taken.x >= right || takenRight <= box.x || m_taken.y >= bottom || takenBottom <= box.y) {
        return box;
      }
      struct Side {
        wlr_box box;
        bool across; // it gives up width
        bool atEdge; // nothing is left on the other side of the keyboard
      };
      const std::array<Side, 4> all{{
          {{box.x, box.y, box.width, m_taken.y - box.y}, false, takenBottom >= bottom},
          {{box.x, takenBottom, box.width, bottom - takenBottom}, false, m_taken.y <= box.y},
          {{box.x, box.y, m_taken.x - box.x, box.height}, true, takenRight >= right},
          {{takenRight, box.y, right - takenRight, box.height}, true, m_taken.x <= box.x},
      }};
      std::optional<wlr_box> best;
      double bestShare = 0.0;
      for (const Side& side : all) {
        if (sides != Sides::All && side.across != (sides == Sides::LeftRight)) {
          continue;
        }
        const double share = side.across ? static_cast<double>(side.box.width) / box.width
                                         : static_cast<double>(side.box.height) / box.height;
        if (share >= (side.atEdge ? kShareAtEdge : kShare) && share > bestShare) {
          best = side.box;
          bestShare = share;
        }
      }
      return best;
    }

    [[nodiscard]] wlr_box beside(const wlr_box& box, Sides sides = Sides::All) const {
      return part(box, sides).value_or(box);
    }

  private:
    wlr_box m_taken{};
  };

} // namespace andromeda
