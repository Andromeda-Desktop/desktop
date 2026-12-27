#pragma once

#include "document_model.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

// The marks on a page (highlights, notes, drawings, shapes, signatures, typed words).
namespace viewer {

  struct HighlightColor {
    std::string_view name; // the i18n key under viewer.colors, and what the state holds
    std::uint32_t rgb = 0;
  };
  // Light enough that black text reads on each when the page multiplies them.
  inline constexpr std::array<HighlightColor, 5> kHighlightColors{
      {{"yellow", 0xffd400}, {"green", 0x8fe388}, {"blue", 0x8ecbff}, {"pink", 0xffa3cf}, {"orange", 0xffb366}}};
  // Of lines and shapes, which cover what is under them: dark enough to see on white paper.
  inline constexpr std::array<HighlightColor, 5> kPenColors{
      {{"red", 0xd92d20}, {"blue", 0x1f5fd6}, {"green", 0x1d8a4a}, {"orange", 0xe07a10}, {"black", 0x1c1c1e}}};
  // The colours a kind of mark comes in; none for one that has its own.
  [[nodiscard]] std::span<const HighlightColor> markColors(std::uint32_t kind);
  // The first colour for a name the list does not know.
  [[nodiscard]] const HighlightColor& namedColor(std::span<const HighlightColor> colors, std::string_view name);
  [[nodiscard]] bool isShape(std::uint32_t kind); // it goes from one point to another

  struct Mark {
    RectF area; // points, origin top left of the page
    std::uint32_t id = 0;
    std::uint32_t kind = 0; // preview::kAnnot*
    std::uint32_t rgb = 0;
    RectF ends; // from where (x0, y0) to where (x1, y1) a shape goes; zeros for the rest
    float pen = 0.0F;
    [[nodiscard]] bool hasEnds() const noexcept { return ends.x0 != ends.x1 || ends.y0 != ends.y1; }
  };
  // The records of a MarksReply; empty when there are fewer bytes than `count` needs.
  [[nodiscard]] std::vector<Mark> readMarks(std::span<const std::uint8_t> bytes, std::size_t count);
  // The smallest mark at the point, the upper one of two the same size: a note on a highlight stays in reach.
  // Of a shape only its line counts: what it goes around stays in reach.
  [[nodiscard]] const Mark* markAt(const std::vector<Mark>& marks, float x, float y);
  // How far a point is from the line of a shape.
  [[nodiscard]] float distanceTo(std::uint32_t kind, const RectF& ends, float x, float y);
  // Where a shape ends that is drawn from (x0, y0) to a pointer: a line that is nearly level or upright is, and with
  // `even` a line goes in steps of 45 degrees, a box is a square and a circle is round.
  [[nodiscard]] RectF drawnTo(std::uint32_t kind, RectF ends, bool even);

} // namespace viewer
