#pragma once

#include "render/core/color.h"
#include "shell/bar/bar_ink.h"
#include "ui/contrast.h"

#include <algorithm>
#include <cmath>

// The frost behind the text of a bar with no surface. One ink reads over every even wallpaper; over one that is bright
// in one place and dark in another it is lost somewhere, and there the whole bar gets a veil in the ink's opposite, no
// denser than the worst place needs.
namespace bar_frost {

  inline constexpr double kContrast = 4.5;
  // The compositor ends with the exact range of a backdrop at rest, in steps of 1/256.
  inline constexpr float kUnsaid = 0.004F;

  // The probe's scale (linear^(1/2.2)) as the sRGB grey of that luminance.
  [[nodiscard]] inline float greyOf(float measured) noexcept {
    const float linear = std::pow(std::clamp(measured, 0.0F, 1.0F), 2.2F);
    return linear <= 0.0031308F ? linear * 12.92F : 1.055F * std::pow(linear, 1.0F / 2.4F) - 0.055F;
  }

  [[nodiscard]] inline Color grey(float value) noexcept { return Color{value, value, value, 1.0F}; }

  // The contrast of `text` with a veil of `alpha` under it, where the backdrop is at its worst for this ink. `shade`:
  // the alpha of the bar's scrim there, which only white ink has.
  [[nodiscard]] inline double contrastAt(BarInk ink, const Color& text, float worst, float shade, float alpha) {
    float behind = 0.0F;
    if (ink == BarInk::Light) {
      behind = greyOf(worst) * (1.0F - shade) * (1.0F - alpha);
    } else {
      // White brightens a grey more than a pure colour of the same luminance, so the backdrop counts as part full
      // brightness and part black.
      const float linear = std::pow(std::clamp(worst, 0.0F, 1.0F), 2.2F);
      const float veil = alpha <= 0.04045F ? alpha / 12.92F : std::pow((alpha + 0.055F) / 1.055F, 2.4F);
      behind = greyOf(std::pow(linear + (1.0F - linear) * veil, 1.0F / 2.2F));
    }
    return contrastRatio(lerpColor(grey(behind), Color{text.r, text.g, text.b, 1.0F}, text.a), grey(behind));
  }

  // How dense the veil has to be, 0 to 1; 0 on a wallpaper that carries this ink everywhere. `flip`: the brightness the
  // ink changes at. No part past it, and the ink is the right one for each: near it that is a little under kContrast, and
  // an even wallpaper stays bare all the same.
  [[nodiscard]] inline float
  strength(BarInk ink, const Color& text, float darkest, float brightest, float shade, float flip) {
    const float worst = ink == BarInk::Light ? brightest + kUnsaid : darkest - kUnsaid;
    const bool suits = ink == BarInk::Light ? brightest <= flip + kUnsaid : darkest >= flip - kUnsaid;
    if (suits || contrastAt(ink, text, worst, shade, 0.0F) >= kContrast) {
      return 0.0F;
    }
    float low = 0.0F;
    float high = 1.0F;
    for (int i = 0; i < 12; ++i) {
      const float middle = (low + high) * 0.5F;
      (contrastAt(ink, text, worst, shade, middle) >= kContrast ? high : low) = middle;
    }
    return high;
  }

  // A veil below 0 is black, above 0 white: a change of ink goes through none.
  [[nodiscard]] constexpr float signedVeil(BarInk ink, float strength) noexcept {
    return ink == BarInk::Light ? -strength : strength;
  }

  // How much of the blur shows under a veil: all of it once the veil can be seen.
  [[nodiscard]] inline float blurUnder(float veil) noexcept { return std::min(1.0F, std::abs(veil) / 0.12F); }

} // namespace bar_frost
