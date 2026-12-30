#include "shell/bar/bar_ink.h"

#include "tokens/bar_scrim.h"
#include "ui/contrast.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "tests/test_main.h"

#include <cstdio>
#include <print>
#include <random>

// One brightness gives one ink, whatever the bar had before: after any walk of random backdrops a wallpaper has the ink
// it has on a new bar.
TEST_MAIN(bar_ink) {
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
  for (const bool bare : {true, false}) {
    if (barInkTone(BarInk::Light, bare) != PaletteTone::Dark || barInkTone(BarInk::Dark, bare) != PaletteTone::Light) {
      std::println(stderr, "bar_ink_test: white ink needs the dark palette and dark ink the light one");
      return 1;
    }
  }
  if (barInkTone(std::nullopt, false) != PaletteTone::Scheme) {
    std::println(stderr, "bar_ink_test: a bar with a body starts in the scheme's tone");
    return 1;
  }
  if (!barInkFollowsBackdrop(false, 0.0F, false) || !barInkFollowsBackdrop(false, kBarBodyCarriesInk - 0.01F, false)) {
    std::println(stderr, "bar_ink_test: a full-width bar's ink must follow the backdrop it shows");
    return 1;
  }
  if (barInkFollowsBackdrop(false, 0.0F, true) || barInkFollowsBackdrop(false, kBarBodyCarriesInk, false)) {
    std::println(stderr, "bar_ink_test: on a body that carries its ink the bar must keep the scheme");
    return 1;
  }
  // The text of a bar that keeps the scheme reads over any wallpaper.
  for (const PaletteTone tone : {PaletteTone::Light, PaletteTone::Dark}) {
    const Color body = colorForRole(ColorRole::TintRegular, tone);
    const Color text = colorForRole(ColorRole::Label1, tone);
    for (const float wallpaper : {0.0F, 1.0F}) {
      const Color behind = lerpColor(
          Color{wallpaper, wallpaper, wallpaper, 1.0F}, Color{body.r, body.g, body.b, 1.0F}, kBarBodyCarriesInk
      );
      const double contrast = contrastRatio(lerpColor(behind, Color{text.r, text.g, text.b, 1.0F}, text.a), behind);
      if (contrast < 4.5) {
        std::println(
            stderr, "bar_ink_test: the {} body gives its text {:.2f}:1 over a {} wallpaper",
            tone == PaletteTone::Light ? "light" : "dark", contrast, wallpaper > 0.0F ? "white" : "black"
        );
        return 1;
      }
    }
  }
  if (barInkFollowsBackdrop(true, 0.6F, false)) {
    std::println(stderr, "bar_ink_test: islands take the ink of their glass");
    return 1;
  }
  return 0;
}
