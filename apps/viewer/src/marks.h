#pragma once

#include "document_model.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

// The marks on a page (highlights, notes, drawings, signatures, typed words).
namespace viewer {

  struct HighlightColor {
    std::string_view name; // the i18n key under viewer.colors, and what the state holds
    std::uint32_t rgb = 0;
  };
  // Light enough that black text reads on each when the page multiplies them.
  inline constexpr std::array<HighlightColor, 5> kHighlightColors{
      {{"yellow", 0xffd400}, {"green", 0x8fe388}, {"blue", 0x8ecbff}, {"pink", 0xffa3cf}, {"orange", 0xffb366}}};
  // The first colour for a name this list does not know.
  [[nodiscard]] const HighlightColor& highlightColor(std::string_view name);
  [[nodiscard]] const HighlightColor* highlightColor(std::uint32_t rgb);

  struct Mark {
    RectF area; // points, origin top left of the page
    std::uint32_t id = 0;
    std::uint32_t kind = 0; // preview::kAnnot*
    std::uint32_t rgb = 0;
  };
  // The records of a MarksReply; empty when there are fewer bytes than `count` needs.
  [[nodiscard]] std::vector<Mark> readMarks(std::span<const std::uint8_t> bytes, std::size_t count);
  // The smallest mark at the point, the upper one of two the same size: a note on a highlight stays in reach.
  [[nodiscard]] const Mark* markAt(const std::vector<Mark>& marks, float x, float y);

} // namespace viewer
