#include "layout/layout_motion.h"

#include <algorithm>
#include <cmath>

namespace andromeda {

  namespace {

    int lerpEdge(int from, int to, double progress) {
      return static_cast<int>(std::lround(from + (to - from) * progress));
    }

  } // namespace

  wlr_box interpolateBox(const wlr_box& from, const wlr_box& to, double progress) {
    const int left = lerpEdge(from.x, to.x, progress);
    const int top = lerpEdge(from.y, to.y, progress);
    const int right = lerpEdge(from.x + from.width, to.x + to.width, progress);
    const int bottom = lerpEdge(from.y + from.height, to.y + to.height, progress);
    return {left, top, std::max(0, right - left), std::max(0, bottom - top)};
  }

  wlr_box interpolateBox(const wlr_box& from, const wlr_box& to, double positionProgress, double sizeProgress) {
    if (positionProgress == sizeProgress) {
      return interpolateBox(from, to, positionProgress);
    }
    return {
        lerpEdge(from.x, to.x, positionProgress),
        lerpEdge(from.y, to.y, positionProgress),
        std::max(0, lerpEdge(from.width, to.width, sizeProgress)),
        std::max(0, lerpEdge(from.height, to.height, sizeProgress)),
    };
  }

  bool keepsSeparation(const MotionBox& a, const MotionBox& b) {
    // `lo` entirely on the low side of `hi` along one axis, touching allowed.
    const auto leftOf = [](const wlr_box& lo, const wlr_box& hi) { return lo.x + lo.width <= hi.x; };
    const auto above = [](const wlr_box& lo, const wlr_box& hi) { return lo.y + lo.height <= hi.y; };
    return (leftOf(a.from, b.from) && leftOf(a.to, b.to))
        || (leftOf(b.from, a.from) && leftOf(b.to, a.to))
        || (above(a.from, b.from) && above(a.to, b.to))
        || (above(b.from, a.from) && above(b.to, a.to));
  }

  std::optional<SlideIn>
  slideInFrom(const wlr_box& slot, std::span<const MotionBox> members, const wlr_box& viewport) {
    const auto overlap = [](const wlr_box& a, const wlr_box& b) {
      const long w = std::min(a.x + a.width, b.x + b.width) - std::max(a.x, b.x);
      const long h = std::min(a.y + a.height, b.y + b.height) - std::max(a.y, b.y);
      return w > 0 && h > 0 ? w * h : 0L;
    };
    const MotionBox* yielder = nullptr;
    long most = 0;
    for (const MotionBox& member : members) {
      if (const long area = overlap(member.from, slot); area > most) {
        most = area;
        yielder = &member;
      }
    }
    if (yielder == nullptr) {
      return std::nullopt;
    }
    const wlr_box& from = yielder->from;
    const wlr_box& to = yielder->to;
    const int right = slot.x + slot.width;
    const int bottom = slot.y + slot.height;
    const int dx = from.x - to.x;
    const int dy = from.y - to.y;
    const auto scrolls = [dx, dy](const MotionBox& member) {
      return member.from.x - member.to.x == dx
          && member.from.y - member.to.y == dy
          && member.from.width == member.to.width
          && member.from.height == member.to.height;
    };
    const bool beside = to.x + to.width <= slot.x || to.x >= right || to.y + to.height <= slot.y || to.y >= bottom;
    if (beside && std::ranges::all_of(members, scrolls)) {
      wlr_box carried{slot.x + dx, slot.y + dy, slot.width, slot.height};
      if (dx > 0) {
        carried.x = std::max(carried.x, viewport.x + viewport.width);
      } else if (dx < 0) {
        carried.x = std::min(carried.x, viewport.x - slot.width);
      }
      if (dy > 0) {
        carried.y = std::max(carried.y, viewport.y + viewport.height);
      } else if (dy < 0) {
        carried.y = std::min(carried.y, viewport.y - slot.height);
      }
      return SlideIn{.from = carried};
    }
    if (to.x + to.width <= slot.x) {
      return SlideIn{.from = {right, slot.y, 0, slot.height}};
    }
    if (to.x >= right) {
      return SlideIn{.from = {slot.x, slot.y, 0, slot.height}, .anchor = {.right = true}};
    }
    if (to.y + to.height <= slot.y) {
      return SlideIn{.from = {slot.x, bottom, slot.width, 0}};
    }
    if (to.y >= bottom) {
      return SlideIn{.from = {slot.x, slot.y, slot.width, 0}, .anchor = {.bottom = true}};
    }
    return std::nullopt;
  }

} // namespace andromeda
