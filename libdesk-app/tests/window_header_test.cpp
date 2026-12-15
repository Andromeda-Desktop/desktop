#include "app/window_header.h"

#include "design_tokens.h"

using window_header::accessoryWidth;
using window_header::leadingPadding;

constexpr bool fits(float s) {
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

static_assert(fits(1.0F) && fits(1.25F) && fits(1.5F) && fits(2.0F));

int main() {
  return Tokens::componentWindowHeader == 36.0F && Tokens::componentWindowCaption == 36.0F &&
                 Tokens::sizeControlM + Tokens::spaceP4 <= Tokens::componentWindowHeader &&
                 Tokens::sizeControlM + Tokens::spaceP4 <= Tokens::componentWindowCaption
             ? 0 : 1;
}
