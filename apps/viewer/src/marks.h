#pragma once

#include "document_model.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

// The marks on a page (highlights, notes, drawings, signatures) and the history of changes to them.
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

  struct Edit {
    enum class Change : std::uint8_t { Add, Remove, Color };
    std::uint32_t id = 0; // the helper's annotation id
    std::size_t page = 0;
    std::uint32_t kind = 0;
    std::uint32_t rgb = 0;
    std::vector<std::uint8_t> body; // Add only: what the helper gets
    Change change = Change::Add;
    std::uint32_t was = 0; // Color only: 0xRRGGBB before it
  };
  // A save dropped the marks that the first `depth` edits took away: every edit of those marks goes, as none can come
  // back. Returns how many of the first `depth` stay.
  std::size_t forgetRemoved(std::vector<Edit>& edits, std::size_t depth);

} // namespace viewer
