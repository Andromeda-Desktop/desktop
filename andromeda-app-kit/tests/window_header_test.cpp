#include "app/window_header.h"

#include "design_tokens.h"
#include "tokens/window.h"

using window_header::accessoryWidth;
using window_header::leadingPadding;
using window_header::slotAccessoryWidth;

// A path of natural width 300 beside tools that want 520 and fold down to 200: a wide row gives the tools all they
// want and the path the rest; then the path keeps up to half; then only the tools' last button is
// left beside it, and at last the path alone.
constexpr bool slotFits() {
  const auto tools = [](float row, float path) { return slotAccessoryWidth(row, path, 96.0F, 200.0F, 520.0F, 32.0F); };
  return tools(1000.0F, 300.0F) == 520.0F && tools(700.0F, 300.0F) == 400.0F && tools(500.0F, 300.0F) == 250.0F &&
         tools(500.0F, 100.0F) == 400.0F && tools(360.0F, 300.0F) == 200.0F && tools(290.0F, 300.0F) == 32.0F &&
         tools(110.0F, 300.0F) == 14.0F && tools(80.0F, 300.0F) == 0.0F && tools(0.0F, 300.0F) == 0.0F &&
         // A path shorter than the field's least width costs no tools.
         tools(500.0F, 40.0F) == 404.0F && tools(1000.0F, 40.0F) == 520.0F;
}
static_assert(slotFits());

bool fits(float s) {
  const float normal = 8 * s;
  const float native = 80 * s;
  const auto plain = window_header::vertical(Tokens::componentWindowHeader, 0.0F, s);
  const auto files = window_header::vertical(Tokens::componentWindowHeader, Tokens::spaceP4, s);
  if (plain.height != 36 * s || plain.top != 0.0F || files.height != 40 * s || files.top != 4 * s
      || files.height - files.top != plain.height) {
    return false;
  }
  for (int visible = 0; visible <= 240; ++visible) {
    const float sidebar = static_cast<float>(visible) * s;
    if (leadingPadding(0, sidebar, normal) != normal || sidebar + leadingPadding(native, sidebar, normal) < native) {
      return false;
    }
  }
  if (leadingPadding(native, 240 * s, normal) != normal || leadingPadding(native, 56 * s, normal) != 24 * s) {
    return false;
  }
  // Long title, then a narrower window where the accessory has to fold, then restore the full title.
  const auto accessory = [s](float width) {
    return accessoryWidth(width * s, 224 * s, 96 * s, 156 * s, 100 * s, 32 * s);
  };
  return accessory(240) == 144 * s && accessory(164) == 68 * s && accessory(100) == 32 * s &&
         accessory(400) == 176 * s && accessory(240) == 144 * s;
}

int main() {
  return fits(1.0F) && fits(1.25F) && fits(1.5F) && fits(2.0F) && Tokens::componentWindowHeader == 36.0F && Tokens::componentWindowCaption == 36.0F &&
                 Tokens::sizeControlM + Tokens::spaceP4 <= Tokens::componentWindowHeader &&
                 Tokens::sizeControlM + Tokens::spaceP4 <= Tokens::componentWindowCaption
             ? 0 : 1;
}
