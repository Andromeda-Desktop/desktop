#include "glass_material.h"

namespace glass {

  namespace {
  // The least tint desktop glass takes: enough to carry a tint colour, so the compositor can dim through the density.
  constexpr float kClearTint = 0.04F;
  // Shape tint at the lowest Tint position: {light glass, dark glass}. The backdrop stays visible, and the density path
  // (adaptDensity) adds the light overlay over a backdrop of the content's tone.
  constexpr float kShapeTint[2] = {0.10F, 0.16F};
  // Over a low-contrast backdrop glass moves at least this fraction of its gap to opaque, in its own colour: light glass
  // over black thickens to read as light, dark glass over white to read as dark (about 65 % white or black, ink near 7:1).
  constexpr float kDenseOverlay = 0.6F;
  // Clarity 0 blurs at full size, 1 not at all: shapes span 0.85 (Soft) to 0.45 (Strong), so every surface keeps a real
  // blur, like Apple's Regular glass.
  constexpr float kShapeClarity[2] = {0.85F, 0.45F};
  // Menus sit over windows and text, so they blur about 4x a shape at the default (Soft 0.30 to Strong 0): text under
  // them does not show through.
  constexpr float kMenuClarity[2] = {0.30F, 0.0F};
  // Backdrop luminance of full density (toward the tint's own tone) and of none.
  constexpr float kAdaptLuminance[2] = {0.2F, 0.75F};
  // The old Liquid Blur default.
  constexpr double kOldLiquidBlur = 0.1;

  float at(float v, float low, float mid, float high) noexcept {
    v = std::clamp(v, 0.0F, 1.0F);
    return v < 0.5F ? std::lerp(low, mid, v * 2.0F) : std::lerp(mid, high, v * 2.0F - 1.0F);
  }

  // The window Blur slider position that looks like Liquid Blur `liquidBlur` did.
  double oldSheetBlur(double liquidBlur) noexcept {
    const double a = 0.3 * (1.0 - liquidBlur) / 0.7;
    return a >= 0.25 ? (1.0 - a) / 1.5 : 0.5 + 2.0 * (0.25 - a);
  }
  } // namespace

  const float kLegibleInk2[2] = {0.80F, 0.86F};
  const float kLegibleInk3[2] = {0.62F, 0.60F};
  const float kGlassInk1 = 1.0F;
  const float kGlassInk2 = 0.75F;
  const float kMergeReach = 24.0F;
  const float kPointerLightReach = 128.0F;
  const float kAdaptDeadband = 0.04F;

  Tone compactTone(Tone current, float luminance) noexcept {
    if (current == Tone::Scheme && luminance >= 0.0F && luminance <= 1.0F) {
      return luminance < 0.45F ? Tone::Dark : Tone::Light;
    }
    if (luminance >= 0.0F && luminance <= 0.42F) {
      return Tone::Dark;
    }
    if (luminance >= 0.48F && luminance <= 1.0F) {
      return Tone::Light;
    }
    return current;
  }

  std::optional<OldStyle> oldStyle(std::string_view name) noexcept {
    if (name == "frosted") {
      return OldStyle::Frosted;
    }
    if (name == "liquid") {
      return OldStyle::Liquid;
    }
    if (name == "clear") {
      return OldStyle::Clear;
    }
    if (name == "tinted") {
      return OldStyle::Tinted;
    }
    return std::nullopt;
  }

  Sliders convert(const OldSettings& old) noexcept {
    const double blur = 0.5 + 0.5 * std::max(0.0, old.liquidBlur - kOldLiquidBlur) / (1.0 - kOldLiquidBlur);
    Sliders out{.lens = old.liquid};
    switch (old.style) {
    case OldStyle::Liquid:
      out.tint = std::max(0.0, 2.0 * (old.liquidTint - 0.5));
      out.blur = blur;
      out.windowTint = old.liquidTint;
      out.windowBlur = oldSheetBlur(old.liquidBlur);
      break;
    case OldStyle::Clear:
      out.tint = 0.0;
      out.blur = blur;
      out.windowTint = old.glass;
      out.windowBlur = old.liquidBlur;
      break;
    case OldStyle::Tinted:
      out.tint = 0.5;
      out.blur = 0.5;
      out.windowTint = 0.5;
      out.windowBlur = 0.5;
      break;
    case OldStyle::Frosted:
      out.tint = 0.5 + 0.5 * old.glass;
      out.blur = 0.5 * old.frost;
      out.windowTint = old.glass;
      out.windowBlur = old.frost;
      break;
    }
    return out;
  }

  float referenceOpacity(Kind kind, bool light) noexcept {
    return kind == Kind::Shape ? 0.70F : light ? 0.88F : 0.92F;
  }

  Material material(Kind kind, const Settings& settings, bool light) noexcept {
    if (settings.reduceTransparency) {
      return {};
    }
    const bool sheet = kind == Kind::Sheet;
    // Desktop Tint 0 to 1 spans the middle to the frosted end of the tint curve.
    const float g = sheet ? settings.windowTint : 0.5F + 0.5F * std::clamp(settings.tint, 0.0F, 1.0F);
    const auto curve = [&](float clear, float tinted, float frosted) { return at(g, clear, tinted, frosted); };
    // Desktop Blur 0.5 is each surface's own blur; below it the blur goes on softening, above it strengthens to full.
    const float desktopBlur = std::clamp(settings.blur, 0.0F, 1.0F);
    const float softness = desktopBlur < 0.5F ? 0.2F * desktopBlur : 0.1F + 1.8F * (desktopBlur - 0.5F);
    float tint = 0.0F;
    float clarity = 0.0F;
    switch (kind) {
    case Kind::Shape:
      tint = light ? curve(kClearTint, kShapeTint[0], 0.84F) : curve(kClearTint, kShapeTint[1], 0.70F);
      clarity = std::lerp(kShapeClarity[0], kShapeClarity[1], softness);
      break;
    case Kind::Sheet:
      tint = light ? curve(0.60F, 0.84F, 0.97F) : curve(0.46F, 0.66F, 0.99F);
      clarity = 0.7F * at(settings.windowBlur, 1.0F, 0.25F, 0.0F);
      break;
    case Kind::Menu:
      tint = light ? curve(0.60F, 0.84F, 0.97F) : curve(0.46F, 0.66F, 0.99F);
      clarity = std::lerp(kMenuClarity[0], kMenuClarity[1], softness);
      break;
    case Kind::Tooltip:
      tint = light ? curve(0.70F, 0.84F, 0.95F) : curve(0.80F, 0.88F, 0.99F);
      clarity = std::lerp(kShapeClarity[0], kShapeClarity[1], softness);
      break;
    }
    // No sharp lens layer: the bezel bends the blurred backdrop, so the blur reaches the edge with no hard band.
    return {
        .tint = tint, .level = std::lerp(0.1F, 1.0F, std::clamp(settings.lens, 0.0F, 1.0F)),
        .rim = settings.edgeReflection ? at(settings.lens, 0.4F, 1.0F, 1.0F) * std::clamp(settings.edgeReflectionStrength, 0.0F, 1.0F) : 0.0F,
        .lens = 0.0F, .clarity = clarity,
        .blurStrength = blurStrength(clarity), .dense = kind == Kind::Tooltip ? 0.5F * kDenseOverlay : kDenseOverlay
    };
  }

  float tintFor(const Material& m, Kind kind, bool light, float opacity) noexcept {
    return opacity >= 1.0F || m.tint >= 1.0F ? 1.0F : std::min(1.0F, m.tint * opacity / referenceOpacity(kind, light));
  }

  float adaptDensity(bool lightTint, float luminance) noexcept {
    const float own = lightTint ? luminance : 1.0F - luminance;
    const float x = std::clamp((kAdaptLuminance[1] - own) / (kAdaptLuminance[1] - kAdaptLuminance[0]), 0.0F, 1.0F);
    return x * x * (3.0F - 2.0F * x);
  }

} // namespace glass
