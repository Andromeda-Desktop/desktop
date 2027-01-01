#include "shell/bar/bar_frost.h"

#include "shell/bar/bar_scrim.h"
#include "tests/test_main.h"
#include "tokens/bar_scrim.h"
#include "ui/palette.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <print>
#include <random>

namespace {

  const float kFlip = Tokens::componentBarScrimInkFlip;
  constexpr float kBarHeight = 24.0F;
  constexpr double kBareReads = 4.1; // white over the brightest wallpaper that keeps it, the least of any without a veil

  float linearOf(float srgb) { return srgb <= 0.04045F ? srgb / 12.92F : std::pow((srgb + 0.055F) / 1.055F, 2.4F); }

  // What the compositor measures of a colour.
  float measured(const Color& c) {
    return std::pow(0.2126F * linearOf(c.r) + 0.7152F * linearOf(c.g) + 0.0722F * linearOf(c.b), 1.0F / 2.2F);
  }

  Color text(BarInk ink) { return colorForRole(ColorRole::Label1, barInkTone(ink, true)); }

  float shade(BarInk ink) { return ink == BarInk::Light ? bar_scrim::alphaAt(kBarHeight * 0.5F) : 0.0F; }

  float strength(BarInk ink, float darkest, float brightest) {
    return bar_frost::strength(ink, text(ink), darkest, brightest, shade(ink), kFlip);
  }

  // The text over this colour as the bar draws it: the scrim of white ink, then the veil.
  double drawn(BarInk ink, const Color& backdrop, float veil) {
    Color behind = lerpColor(backdrop, Color{0.0F, 0.0F, 0.0F, 1.0F}, shade(ink));
    const float end = ink == BarInk::Light ? 0.0F : 1.0F;
    behind = lerpColor(behind, Color{end, end, end, 1.0F}, veil);
    const Color label = text(ink);
    return contrastRatio(lerpColor(behind, Color{label.r, label.g, label.b, 1.0F}, label.a), behind);
  }

} // namespace

TEST_MAIN(bar_frost) {
  // An even wallpaper of any brightness has no frost, also where the ink flips.
  for (int i = 0; i <= 1000; ++i) {
    const float even = static_cast<float>(i) / 1000.0F;
    const BarInk ink = barInkOver(even, kFlip);
    if (const float veil = strength(ink, even, even); veil != 0.0F) {
      std::println(stderr, "bar_frost_test: an even wallpaper of {:.3f} gets a veil of {:.3f}", even, veil);
      return 1;
    }
  }

  // Random wallpapers of a few colours: the ink that their mean gives reads over each of them, and the veil is no
  // denser than that takes.
  std::mt19937 rng(20270102);
  std::uniform_real_distribution<float> unit(0.0F, 1.0F);
  int frosted = 0;
  int clear = 0;
  for (int run = 0; run < 20000; ++run) {
    std::array<Color, 4> patches{};
    float sum = 0.0F;
    float darkest = 1.0F;
    float brightest = 0.0F;
    for (Color& patch : patches) {
      const float grey = unit(rng);
      patch = run % 3 == 0 ? Color{grey, grey, grey, 1.0F}
          : run % 3 == 1   ? Color{unit(rng), unit(rng), unit(rng), 1.0F}
                           : Color{std::round(unit(rng)), std::round(unit(rng)), std::round(unit(rng)), 1.0F};
      const float bright = measured(patch);
      sum += std::pow(bright, 2.2F);
      darkest = std::min(darkest, bright);
      brightest = std::max(brightest, bright);
    }
    const BarInk ink = barInkOver(std::pow(sum / 4.0F, 1.0F / 2.2F), kFlip);
    const float veil = strength(ink, darkest, brightest);
    for (const Color& patch : patches) {
      if (const double contrast = drawn(ink, patch, veil); contrast < (veil > 0.0F ? bar_frost::kContrast - 0.02 : kBareReads)) {
        std::println(
            stderr, "bar_frost_test: {} ink reads {:.2f}:1 over ({:.2f} {:.2f} {:.2f}) with a veil of {:.2f}",
            ink == BarInk::Light ? "white" : "dark", contrast, patch.r, patch.g, patch.b, veil
        );
        return 1;
      }
    }
    ++(veil > 0.0F ? frosted : clear);
  }
  if (frosted < 1000 || clear < 1000) {
    std::println(stderr, "bar_frost_test: {} frosted and {} clear wallpapers prove nothing", frosted, clear);
    return 1;
  }

  // Half white, half black, the worst there is: the wallpaper still shows through.
  for (const BarInk ink : {BarInk::Light, BarInk::Dark}) {
    if (const float veil = strength(ink, 0.0F, 1.0F); veil < 0.2F || veil > 0.6F) {
      std::println(stderr, "bar_frost_test: black beside white gets a veil of {:.2f}", veil);
      return 1;
    }
    // A wallpaper that gets worse never gets less.
    float last = 0.0F;
    for (int i = 0; i <= 100; ++i) {
      const float away = static_cast<float>(i) / 100.0F;
      const float veil = strength(ink, 1.0F - away, away);
      if (veil < last - 0.001F) {
        std::println(stderr, "bar_frost_test: the veil falls from {:.3f} to {:.3f} at {:.2f}", last, veil, away);
        return 1;
      }
      last = veil;
    }
  }
  return 0;
}
