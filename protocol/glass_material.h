#pragma once

// The Glass slider mapping (CLAUDE.md Decisions "Glass slider", "One glass system"), shared so the shell
// (through andromeda-ui Style::glassMaterial) and the compositor use the same values. No other code maps them. The
// tuning values and the functions that read them live in glass_material.cpp, so a tuning change rebuilds one file.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string_view>

namespace glass {

  // Shape: small liquid shapes (bar islands, dock, center island, launcher pill). Sheet: panels, sheets, cards,
  // windows. Menu: menus and popovers. Tooltip: tooltips (denser tint for small text).
  enum class Kind : std::uint8_t { Shape, Sheet, Menu, Tooltip };

  struct Material {
    // Tint alpha over the blur at the kind's reference opacity; 1 = solid (Reduce Transparency).
    float tint = 1.0F;
    // dsk_surface_v1 liquid [0]: rim refraction strength (the Liquid slider).
    float level = 0.0F;
    // dsk_surface_v1 liquid [1]: the specular rim.
    float rim = 0.0F;
    // dsk_surface_v1 liquid [2] (v9): the sharp backdrop through the rim band; costs a backdrop copy.
    float lens = 0.0F;
    // dsk_surface_v1 blur [0] (v15): how much lighter the blur is, 0 full size to 1 the lightest (the Blur slider).
    float clarity = 0.0F;
    // Blur size, 0 to 1: blurStrength(clarity).
    float blurStrength = 1.0F;
    // dsk_surface_v1 liquid [3]: the fraction of the gap to opaque a full density closes (denser).
    float dense = 0.0F;

    bool operator==(const Material&) const = default;
  };

  // Glass under a surface that paints its own fill: the backdrop blur alone, no tint, rim or lens.
  inline constexpr Material kBlurOnly{.tint = 0.0F};

  // Ink alpha label_2 and label_3 (dim by design) reach at full density:
  // {light glass (dark ink), dark glass (light ink)}. Secondary ink rises to these with the surface's density.
  extern const float kLegibleInk2[2];
  extern const float kLegibleInk3[2];
  // Least ink alpha label_1 and label_2 take on any glass surface: the tokens' alpha lets the backdrop through.
  extern const float kGlassInk1;
  extern const float kGlassInk2;

  // The palette a kind's glass and content take. Dark: dark glass with white content in both schemes.
  enum class Tone : std::uint8_t { Scheme, Dark, Light };

  // The ink tone over a backdrop of `luminance`. The first measurement (from Scheme) splits at 0.45, so glass that first
  // meets one backdrop picks one tone, whatever the scheme; a measured tone holds until the backdrop leaves 0.42-0.48.
  [[nodiscard]] Tone compactTone(Tone current, float luminance) noexcept;

  // Glass shapes of one surface with the same material join by a smooth union within this many logical px, so shapes
  // that move together merge and split like one liquid (gaps under about half of it bridge).
  extern const float kMergeReach;
  // Glass rims within this many logical px of the pointer turn their key light toward it.
  extern const float kPointerLightReach;
  // Clarity 0 blurs at full size, 1 not at all.
  [[nodiscard]] constexpr float blurStrength(float clarity) noexcept { return 1.0F - clarity; }

  // The Glass settings (appearance.*), every slider 0 to 1.
  struct Settings {
    // Desktop glass (appearance.glass_tint, glass_blur, glass_lens), as RoleSettings takes them.
    float tint = 0.0F;
    float blur = 0.5F;
    float lens = 0.5F;
    // Specular edge and its pointer light (appearance.edge_reflection).
    bool edgeReflection = true;
    // Its brightness, 0 to 1 (appearance.edge_reflection_strength).
    float edgeReflectionStrength = 0.5F;
    // App window glass (appearance.window_glass_tint, window_glass_blur).
    float windowTint = 0.5F;
    float windowBlur = 0.4F;
    bool reduceTransparency = false;

    bool operator==(const Settings&) const = default;
  };

  // The glass-style numbers an older portal and settings file hold.
  enum class OldStyle : std::uint8_t { Frosted, Liquid, Clear, Tinted };
  [[nodiscard]] std::optional<OldStyle> oldStyle(std::string_view name) noexcept;

  // The removed glass keys at their old defaults.
  struct OldSettings {
    OldStyle style = OldStyle::Liquid;
    double liquidTint = 0.5;
    double liquidBlur = 0.1;
    double glass = 0.35;
    double frost = 1.0;
    double liquid = 0.5;
  };

  struct Sliders {
    double tint = 0.0;
    double blur = 0.5;
    double lens = 0.5;
    double windowTint = 0.5;
    double windowBlur = 0.4;
  };

  // The sliders that look like the old keys did.
  [[nodiscard]] Sliders convert(const OldSettings& old) noexcept;

  // The liquid-blur an older app reads to show `windowBlur`.
  [[nodiscard]] constexpr double oldLiquidBlur(double windowBlur) noexcept {
    const double a = windowBlur <= 0.5 ? 1.0 - 1.5 * windowBlur : 0.25 - (windowBlur - 0.5) / 2.0;
    return std::clamp(1.0 - a * 0.7 / 0.3, 0.0, 1.0);
  }

  // Opacity a configured `opacity` of `kind` is relative to: tint_regular (0.70) for shapes, tint_thick otherwise.
  [[nodiscard]] float referenceOpacity(Kind kind, bool light) noexcept;

  // The material of `kind` for `settings`. light: the glass takes the light curve. Sheet is app window glass and reads
  // the window sliders; the other kinds read the desktop sliders.
  [[nodiscard]] Material material(Kind kind, const Settings& settings, bool light) noexcept;

  // `t` of the way from a to b (a sheet that morphs from a shape).
  [[nodiscard]] inline Material mix(const Material& a, const Material& b, float t) noexcept {
    t = std::clamp(t, 0.0F, 1.0F);
    const float clarity = std::lerp(a.clarity, b.clarity, t);
    return {
        .tint = std::lerp(a.tint, b.tint, t), .level = std::lerp(a.level, b.level, t), .rim = std::lerp(a.rim, b.rim, t),
        .lens = std::lerp(a.lens, b.lens, t), .clarity = clarity, .blurStrength = blurStrength(clarity),
        .dense = std::lerp(a.dense, b.dense, t)
    };
  }

  // The tint for a configured opacity (relative to referenceOpacity); an opacity of 1 is solid.
  [[nodiscard]] float tintFor(const Material& m, Kind kind, bool light, float opacity) noexcept;

  // An opacity relative to tint_regular (0.70) rescaled to tint_thick (0.92), for sheets configured in regular terms.
  [[nodiscard]] constexpr float thickOpacity(float opacity) noexcept {
    return opacity >= 1.0F ? 1.0F : std::min(1.0F, opacity * (0.92F / 0.70F));
  }

  // Large glass adapts its density to the measured backdrop luminance (0 to 1) inside its tone: full density at or
  // past kAdaptLuminance[0] toward the tint's own tone, none from kAdaptLuminance[1]; it glides to each target over
  // kAdaptFadeMs and ignores moves within kAdaptDeadband, so it neither jumps nor pulses over video.
  // kAdaptFadeMs stays constexpr: callers derive constexpr steps from it.
  extern const float kAdaptDeadband;
  inline constexpr int kAdaptFadeMs = 600;
  // A backdrop move that flips the ink's tone (compactTone) reaches the client this long after the backdrop first crossed
  // toward that tone, even while it keeps moving. One and a half probe periods (andromedafx samples once per 100 ms):
  // the sample after a one-sample spike always lands inside it, so a spike does not flip. Moves inside a tone go at once.
  inline constexpr int kAdaptFlipHoldMs = 150;
  [[nodiscard]] float adaptDensity(bool lightTint, float luminance) noexcept;

  // The tint for a backdrop of the tint's own tone, `density` (0 to 1) of the way to full density; `dense` is
  // Material::dense.
  [[nodiscard]] inline float denser(float tint, float density, float dense) noexcept {
    return tint + std::clamp(dense, 0.0F, 1.0F) * (1.0F - tint) * std::clamp(density, 0.0F, 1.0F);
  }

} // namespace glass
