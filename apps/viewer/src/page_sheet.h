#pragma once

#include "document_model.h"

#include <array>

namespace viewer {

  // A sheet of paper, upright. Pages go on it in the middle, never stretched, and a wide page has it across.
  struct Sheet {
    const char* name;
    float width; // mm
    float height;
  };
  constexpr std::array<Sheet, 5> kSheets{Sheet{"A4", 210.0F, 297.0F}, Sheet{"A3", 297.0F, 420.0F}, Sheet{"A5", 148.0F, 210.0F},
                                         Sheet{"Letter", 215.9F, 279.4F}, Sheet{"Legal", 215.9F, 355.6F}};

  // In points.
  [[nodiscard]] PageSize sizeOf(const Sheet& sheet);
  // Of kSheets: what is printed on where this person is.
  [[nodiscard]] std::size_t usualSheet();
  // The sheet the way round that the page is.
  [[nodiscard]] PageSize turnedFor(PageSize page, PageSize sheet);
  // Whether the page has another size than the sheet: as the helper sees it.
  [[nodiscard]] bool differs(PageSize page, PageSize sheet);
  // Where the page lies on the sheet that is turned for it; a smaller one grows only with `grow`.
  [[nodiscard]] RectF placeOn(PageSize page, PageSize sheet, bool grow);

} // namespace viewer
