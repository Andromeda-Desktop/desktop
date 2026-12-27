#include "page_sheet.h"

#include <cmath>
#include <cstdio>

using namespace viewer;

namespace {
  int failures = 0;
  void check(const char* what, bool ok) {
    if (!ok) {
      std::fprintf(stderr, "FAIL %s\n", what);
      ++failures;
    }
  }
  bool is(const RectF& r, float x0, float y0, float x1, float y1) {
    return std::abs(r.x0 - x0) + std::abs(r.y0 - y0) + std::abs(r.x1 - x1) + std::abs(r.y1 - y1) < 0.1F;
  }
} // namespace

int main() {
  const PageSize a4 = sizeOf(kSheets[0]);
  check("A4 is 595 x 842", a4.width == 595.0F && a4.height == 842.0F);
  check("Letter is 612 x 792", sizeOf(kSheets[3]).width == 612.0F && sizeOf(kSheets[3]).height == 792.0F);
  check("a page of A4 stays", !differs({595.28F, 841.89F}, a4) && !differs({842.0F, 595.0F}, a4));
  check("another one does not", differs({612.0F, 792.0F}, a4));
  check("a wide page has it across", turnedFor({800.0F, 600.0F}, a4).width == 842.0F && turnedFor({600.0F, 600.0F}, a4).width == 595.0F);
  check("a small page grows", is(placeOn({297.5F, 300.0F}, a4, true), 0.0F, 121.0F, 595.0F, 721.0F));
  check("or lies in the middle", is(placeOn({295.0F, 342.0F}, a4, false), 150.0F, 250.0F, 445.0F, 592.0F));
  check("a large one always shrinks", is(placeOn({1190.0F, 1684.0F}, a4, false), 0.0F, 0.0F, 595.0F, 842.0F));
  return failures == 0 ? 0 : 1;
}
