#include "marks.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>
#include <set>

namespace viewer {

  namespace {
    // preview::kAnnot*, which this library does without.
    constexpr std::uint32_t kHighlight = 1;
    constexpr std::uint32_t kInk = 3;
    constexpr std::uint32_t kUnderline = 7;
    constexpr std::uint32_t kStrike = 8;
    constexpr std::uint32_t kArrow = 9;
    constexpr std::uint32_t kLine = 10;
    constexpr std::uint32_t kSquare = 11;
    constexpr std::uint32_t kCircle = 12;
    constexpr float kReach = 5.0F; // points around the line of a shape

    float toSegment(float ax, float ay, float bx, float by, float x, float y) {
      const float dx = bx - ax;
      const float dy = by - ay;
      const float long2 = dx * dx + dy * dy;
      const float t = long2 > 0.0F ? std::clamp(((x - ax) * dx + (y - ay) * dy) / long2, 0.0F, 1.0F) : 0.0F;
      return std::hypot(x - ax - t * dx, y - ay - t * dy);
    }
  } // namespace

  std::span<const HighlightColor> markColors(std::uint32_t kind) {
    if (kind == kHighlight) {
      return kHighlightColors;
    }
    return kind == kUnderline || kind == kStrike || kind == kInk || isShape(kind) ? std::span<const HighlightColor>(kPenColors)
                                                                               : std::span<const HighlightColor>{};
  }

  const HighlightColor& namedColor(std::span<const HighlightColor> colors, std::string_view name) {
    const auto it = std::ranges::find(colors, name, &HighlightColor::name);
    return it != colors.end() ? *it : colors.front();
  }

  bool isShape(std::uint32_t kind) { return kind >= kArrow && kind <= kCircle; }

  std::vector<Mark> readMarks(std::span<const std::uint8_t> bytes, std::size_t count) {
    static_assert(sizeof(Mark) == 2 * sizeof(RectF) + 4 * sizeof(std::uint32_t)); // the record as the helper writes it
    if (count == 0 || count > bytes.size() / sizeof(Mark)) {
      return {};
    }
    std::vector<Mark> out(count);
    std::memcpy(out.data(), bytes.data(), count * sizeof(Mark));
    return out;
  }

  const Mark* markAt(const std::vector<Mark>& marks, float x, float y) {
    const auto size = [](const Mark& m) { return (m.area.x1 - m.area.x0) * (m.area.y1 - m.area.y0); };
    const Mark* found = nullptr;
    for (const Mark& mark : marks) {
      const RectF& a = mark.area;
      if (isShape(mark.kind) && mark.hasEnds() && distanceTo(mark.kind, mark.ends, x, y) > kReach) {
        continue;
      }
      if (x >= a.x0 && x <= a.x1 && y >= a.y0 && y <= a.y1 && (found == nullptr || size(mark) <= size(*found))) {
        found = &mark;
      }
    }
    return found;
  }

  float distanceTo(std::uint32_t kind, const RectF& e, float x, float y) {
    if (kind == kSquare) {
      return std::min({toSegment(e.x0, e.y0, e.x1, e.y0, x, y), toSegment(e.x1, e.y0, e.x1, e.y1, x, y),
                       toSegment(e.x1, e.y1, e.x0, e.y1, x, y), toSegment(e.x0, e.y1, e.x0, e.y0, x, y)});
    }
    if (kind == kCircle) {
      const float cx = (e.x0 + e.x1) / 2.0F;
      const float cy = (e.y0 + e.y1) / 2.0F;
      const float rx = std::abs(e.x1 - e.x0) / 2.0F;
      const float ry = std::abs(e.y1 - e.y0) / 2.0F;
      constexpr int kSteps = 48;
      float best = INFINITY;
      for (int i = 0; i < kSteps; ++i) {
        const float a = 2.0F * std::numbers::pi_v<float> * static_cast<float>(i) / kSteps;
        const float b = 2.0F * std::numbers::pi_v<float> * static_cast<float>(i + 1) / kSteps;
        best = std::min(best, toSegment(cx + rx * std::cos(a), cy + ry * std::sin(a), cx + rx * std::cos(b), cy + ry * std::sin(b), x, y));
      }
      return best;
    }
    return toSegment(e.x0, e.y0, e.x1, e.y1, x, y);
  }

  RectF drawnTo(std::uint32_t kind, RectF e, bool even) {
    const float dx = e.x1 - e.x0;
    const float dy = e.y1 - e.y0;
    if (kind == kSquare || kind == kCircle) {
      if (even) {
        const float side = std::max(std::abs(dx), std::abs(dy));
        e.x1 = e.x0 + std::copysign(side, dx);
        e.y1 = e.y0 + std::copysign(side, dy);
      }
      return e;
    }
    if (even) {
      constexpr float kStep = std::numbers::pi_v<float> / 4.0F;
      const float turn = std::round(std::atan2(dy, dx) / kStep) * kStep;
      const float length = std::hypot(dx, dy);
      return {e.x0, e.y0, e.x0 + length * std::cos(turn), e.y0 + length * std::sin(turn)};
    }
    constexpr float kNearly = 0.035F; // two degrees
    if (std::abs(dy) < kNearly * std::abs(dx)) {
      e.y1 = e.y0;
    } else if (std::abs(dx) < kNearly * std::abs(dy)) {
      e.x1 = e.x0;
    }
    return e;
  }

} // namespace viewer
