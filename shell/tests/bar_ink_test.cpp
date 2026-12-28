#include "shell/bar/bar_ink.h"

#include "ui/style.h"

#include <cstdio>
#include <print>
#include <random>

// One brightness gives one ink, whatever the bar had before: after any walk of random backdrops a wallpaper has the ink
// it has on a new bar.
int main() {
  const float kFlip = Tokens::componentBarScrimInkFlip;
  std::mt19937 rng(7);
  std::uniform_real_distribution<float> unit(0.0F, 1.0F);
  for (int walk = 0; walk < 200; ++walk) {
    const float wallpaper = unit(rng);
    const BarInk fresh = barInkOver(wallpaper, kFlip);
    BarInk ink = BarInk::Light;
    for (int i = 0; i < 100; ++i) {
      ink = barInkOver(unit(rng), kFlip);
    }
    ink = barInkOver(wallpaper, kFlip);
    if (ink != fresh || ink != (wallpaper > kFlip ? BarInk::Dark : BarInk::Light)) {
      std::println(stderr, "bar_ink_test: the wallpaper {} changed its ink", wallpaper);
      return 1;
    }
  }
  if (barInkTone(BarInk::Light) == barInkTone(BarInk::Dark)) {
    std::println(stderr, "bar_ink_test: the two inks must map to different palettes");
    return 1;
  }
  if (!barInkFollowsBackdrop(true, false)) {
    std::println(stderr, "bar_ink_test: a bare bar's ink must follow the backdrop");
    return 1;
  }
  if (barInkFollowsBackdrop(true, true)) {
    std::println(stderr, "bar_ink_test: with Reduce Transparency the ink must follow the solid body, not the backdrop");
    return 1;
  }
  if (barInkFollowsBackdrop(false, false)) {
    std::println(stderr, "bar_ink_test: a bar with a body keeps its glass tone");
    return 1;
  }
  return 0;
}
