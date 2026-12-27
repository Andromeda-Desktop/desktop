#pragma once

#include "document_model.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace viewer {

  // A place of the document that may not be as it was in the Word or Excel file made of it.
  struct OfficePlace {
    enum class Why : std::uint8_t {
      Scan = 1, // the page is a picture, and nobody has read its words
      Letters,  // the document does not say what its letters are: they stayed a picture
      Columns,  // a table without lines, whose columns are a guess
      Figures,  // figures that can be read in two ways: they stayed text
      Lost,     // letters nobody can read, in a sheet, which has no pictures
    };
    Why why = Why::Scan;
    std::size_t page = 0;
    std::size_t last = 0; // of the pages in a row that it stands for
    RectF area;           // on the first, in points
  };

  // The data of a CopyOfficed; none when it is not whole.
  [[nodiscard]] std::optional<std::vector<OfficePlace>> readOfficePlaces(std::span<const std::uint8_t> bytes, std::size_t count, std::size_t pages);

} // namespace viewer
