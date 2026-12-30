#include "ui/popup_motion.h"
#include "tests/test_main.h"

namespace {
  constexpr popup_motion::Rect kCard{12.0F, 24.0F, 160.0F, 80.0F};
  using popup_motion::glassFrame;

  // Both side docks keep their attached edge fixed, as do the bottom and top docks.
  constexpr auto left = glassFrame(kCard, 10.0F, 0.875F, 0.25F, 12.0F, 64.0F);
  constexpr auto right = glassFrame(kCard, 10.0F, 0.875F, 0.75F, 172.0F, 64.0F);
  constexpr auto top = glassFrame(kCard, 10.0F, 0.875F, 0.1F, 92.0F, 24.0F);
  constexpr auto bottom = glassFrame(kCard, 10.0F, 0.875F, 0.95F, 92.0F, 104.0F);
  static_assert(left.rect.x == 12.0F && left.rect.width == 140.0F && left.radius == 8.75F);
  static_assert(right.rect.x + right.rect.width == 172.0F);
  static_assert(top.rect.y == 24.0F && top.rect.height == 70.0F);
  static_assert(bottom.rect.y + bottom.rect.height == 104.0F);
  static_assert(top.opacity == 0.1F && right.opacity == 0.75F && bottom.opacity == 0.95F);

  // A fade with reduced motion keeps the full size at every opacity.
  constexpr auto fade = glassFrame(kCard, 10.0F, 1.0F, 0.899F, 92.0F, 104.0F);
  static_assert(fade.rect.x == 12.0F && fade.rect.y == 24.0F && fade.rect.width == 160.0F);
  static_assert(fade.radius == 10.0F && fade.opacity == 0.899F);
  static_assert(glassFrame(kCard, 10.0F, 1.0F, 1.01F, 0.0F, 0.0F).opacity == 1.0F);
  static_assert(glassFrame(kCard, 10.0F, 1.0F, -0.01F, 0.0F, 0.0F).opacity == 0.0F);
}

TEST_MAIN(popup_glass_motion) {
  return 0;
}
