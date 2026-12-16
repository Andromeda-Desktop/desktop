#pragma once

extern "C" {
#include <wlr/util/box.h>
}

#include <optional>
#include <span>

namespace andromeda {

  // One member of a layout transition: the box it leaves and the box it arrives at. Every member of a transition is
  // interpolated with the same progress, so two members separated along an axis in both `from` and `to` never cross.
  struct MotionBox {
    wlr_box from{};
    wlr_box to{};
  };

  // Edges are interpolated independently in double and rounded with lround; width = right - left (may be 0). Rounding
  // edges rather than origin+size keeps two boxes that do not cross in reals from crossing after rounding.
  [[nodiscard]] wlr_box interpolateBox(const wlr_box& from, const wlr_box& to, double progress);

  // Position and size on separate timelines: the origin follows `positionProgress` and the size `sizeProgress`. With
  // equal progresses this is interpolateBox(from, to, progress). Unequal ones can make neighbours overlap mid-way.
  [[nodiscard]] wlr_box
  interpolateBox(const wlr_box& from, const wlr_box& to, double positionProgress, double sizeProgress);

  // True when some axis and order separates `a` and `b` on both sides of the transition, i.e. interpolating them with
  // a shared progress can never make them cross. False marks a pair whose side relation changes (a rearrangement).
  [[nodiscard]] bool keepsSeparation(const MotionBox& a, const MotionBox& b);

  // The box edges a tile's content sticks to while a layout motion crops it; the top-left one otherwise.
  struct MotionAnchor {
    bool right = false;
    bool bottom = false;
  };

  // Where a new tile enters from: a zero-thickness box on the side of its `slot` away from the member that yields the
  // most of that slot, so its moving edge travels with the yielding neighbour's. Its content sticks to that moving
  // edge, so it slides in. When every member only moves by one offset (a scrolled strip), that move carries it at full
  // size instead, from past the `viewport` edge so it does not appear inside the view. Nothing when no member's start box overlaps
  // the slot, or the yielder ends up beside no edge of it.
  struct SlideIn {
    wlr_box from{};
    MotionAnchor anchor{};
  };
  [[nodiscard]] std::optional<SlideIn>
  slideInFrom(const wlr_box& slot, std::span<const MotionBox> members, const wlr_box& viewport);

} // namespace andromeda
