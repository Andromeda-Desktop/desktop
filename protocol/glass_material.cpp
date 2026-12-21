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

  const float kHaloRadius = 0.115F;
  const float kGlassLabel2 = 0.95F;
  const float kHaloOpacity[2] = {0.0F, 0.08F};

  float shadowStrength(float darkest, float brightest) noexcept {
    const float detail = std::clamp((brightest - darkest) * 3.0F, 0.0F, 1.0F);
    return std::lerp(std::clamp(brightest, 0.0F, 1.0F), 1.0F, detail);
  }

  const float kDensityLuminance[2] = {0.25F, 0.8F};
  const float kPanelDense = 0.6F;

  float densityOver(float strength) noexcept {
    const float x = std::clamp(
        (strength - kDensityLuminance[0]) / (kDensityLuminance[1] - kDensityLuminance[0]), 0.0F, 1.0F
    );
    return x * x * (3.0F - 2.0F * x);
  }

  const float kInkSplit = 0.45F;
  const float kInkBand[2] = {0.42F, 0.48F};

  Ink inkOver(std::optional<Ink> current, float median) noexcept {
    if (!(median >= 0.0F && median <= 1.0F)) {
      return current.value_or(Ink::White);
    }
    if (!current) {
      return median >= kInkSplit ? Ink::Dark : Ink::White;
    }
    if (median < kInkBand[0]) {
      return Ink::White;
    }
    if (median >= kInkBand[1]) {
      return Ink::Dark;
    }
    return *current;
  }

  Transmission transmission(float tint, bool increaseContrast) noexcept {
    // a > 2b keeps the transmitted light increasing across the entire backdrop range.
    if (increaseContrast) {
      return {at(tint, 0.54F, 0.50F, 0.46F), 0.12F};
    }
    // The default darkens white to 0.73, macOS 26's Wi-Fi menu over a white page (186/255).
    return {at(tint, 0.95F, 0.87F, 0.78F), at(tint, 0.09F, 0.14F, 0.34F)};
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
        .blurStrength = blurStrength(clarity),
        .dense = kind == Kind::Sheet ? kPanelDense : 0.0F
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
