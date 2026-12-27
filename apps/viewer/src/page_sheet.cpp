#include "page_sheet.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <langinfo.h>

namespace viewer {

  PageSize sizeOf(const Sheet& sheet) {
    constexpr float kPoints = 72.0F / 25.4F;
    return {std::round(sheet.width * kPoints), std::round(sheet.height * kPoints)};
  }

  std::size_t usualSheet() {
#ifdef _NL_PAPER_HEIGHT
    // A number, given as a pointer.
    const auto high = static_cast<int>(reinterpret_cast<std::intptr_t>(nl_langinfo(_NL_PAPER_HEIGHT)));
    return high == 279 ? 3 : 0;
#else
    return 0;
#endif
  }

  PageSize turnedFor(PageSize page, PageSize sheet) {
    const auto [low, high] = std::minmax(sheet.width, sheet.height);
    return page.width > page.height ? PageSize{high, low} : PageSize{low, high};
  }

  bool differs(PageSize page, PageSize sheet) {
    const PageSize to = turnedFor(page, sheet);
    return std::abs(page.width - to.width) > 1.0F || std::abs(page.height - to.height) > 1.0F;
  }

  RectF placeOn(PageSize page, PageSize sheet, bool grow) {
    const PageSize to = turnedFor(page, sheet);
    const float fits = std::min(to.width / std::max(1.0F, page.width), to.height / std::max(1.0F, page.height));
    const float by = grow ? fits : std::min(1.0F, fits);
    const float w = by * page.width;
    const float h = by * page.height;
    return {(to.width - w) / 2.0F, (to.height - h) / 2.0F, (to.width + w) / 2.0F, (to.height + h) / 2.0F};
  }

} // namespace viewer
