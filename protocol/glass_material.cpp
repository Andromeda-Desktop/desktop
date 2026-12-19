#include "glass_material.h"

namespace glass {

  namespace {
  constexpr float kLiquidClarity[2] = {0.85F, 0.45F};
  // Specular rim strength of frosted glass with edge reflection on: a soft glow that marks the edge without a line.
  constexpr float kFrostedRim = 0.6F;

  float at(float v, float low, float mid, float high) {
    v = std::clamp(v, 0.0F, 1.0F);
    return v < 0.5F ? std::lerp(low, mid, v * 2.0F) : std::lerp(mid, high, v * 2.0F - 1.0F);
  }
  } // namespace

  const float kHaloRadius = 0.30F;
  const float kGlassLabel2 = 0.75F;
  const float kHaloOpacity[2] = {0.72F, 1.0F};

  float shadowStrength(float darkest, float brightest) noexcept {
    const float detail = std::clamp((brightest - darkest) * 3.0F, 0.0F, 1.0F);
    return std::lerp(std::clamp(brightest, 0.0F, 1.0F), 1.0F, detail);
  }

  Transmission transmission(float tint, bool increaseContrast) noexcept {
    // Ratio over white a - b: 0.86 (Clearer), 0.70 at the default (the reference photos), 0.44 (Darker, about the
    // old frosted density). a > 2b keeps the output rising with the backdrop, so detail never inverts.
    if (increaseContrast) {
      return {at(tint, 0.66F, 0.58F, 0.50F), 0.12F};
    }
    return {at(tint, 0.95F, 0.87F, 0.78F), at(tint, 0.09F, 0.17F, 0.34F)};
  }
  const float kMergeReach = 24.0F;
  const float kPointerLightReach = 128.0F;
  const float kAdaptDeadband = 0.04F;


  float referenceOpacity(Kind kind, bool light) noexcept {
    return kind == Kind::Shape ? 0.70F : light ? 0.88F : 0.92F;
  }

  Material material(Kind kind, const Settings& settings, bool) noexcept {
    if (settings.reduceTransparency) {
      return {};
    }
    const float clarity = std::lerp(kLiquidClarity[0], kLiquidClarity[1], std::clamp(settings.liquidBlur, 0.0F, 1.0F));
    const float lens = kind == Kind::Sheet ? 0.65F : kind == Kind::Shape ? 0.55F : 0.4F;
    return {
        .tint = 0.0F,
        .level = at(settings.lens, 0.1F, lens, 1.0F),
        .rim = settings.edgeReflection ? at(settings.lens, 0.4F, 1.0F, 1.0F) : 0.0F,
        .clarity = clarity,
        .blurStrength = blurStrength(clarity)
    };
  }

  Material windowMaterial(const Settings& settings, bool light) noexcept {
    if (settings.reduceTransparency) {
      return {};
    }
    const float clarity = 0.7F * at(settings.frost, 1.0F, 0.25F, 0.0F);
    return {
        .tint = light ? at(settings.tint, 0.60F, 0.84F, 0.97F) : at(settings.tint, 0.46F, 0.66F, 0.99F),
        .rim = settings.edgeReflection ? kFrostedRim : 0.0F,
        .clarity = clarity,
        .blurStrength = blurStrength(clarity)
    };
  }

  Material popover(const Settings& settings, bool light) noexcept {
    return material(Kind::Menu, settings, light);
  }

  Material content(const Settings& settings, bool light) noexcept {
    Material m = windowMaterial(settings, light);
    if (settings.reduceTransparency) {
      return m;
    }
    m.clarity = 0.0F;
    m.blurStrength = blurStrength(m.clarity);
    m.tint = std::max(m.tint, referenceOpacity(Kind::Sheet, light));
    return m;
  }

  float tintFor(const Material& m, Kind kind, bool light, float opacity) noexcept {
    return opacity >= 1.0F || m.tint >= 1.0F ? 1.0F : std::min(1.0F, m.tint * opacity / referenceOpacity(kind, light));
  }

} // namespace glass
