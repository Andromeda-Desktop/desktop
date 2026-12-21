#pragma once

// The Glass style and slider mapping (CLAUDE.md Decisions "Glass slider", "One glass system"), shared so the shell
// (through libdesk-ui Style::glassMaterial) and the compositor use the same values. No other code maps them. The
// tuning values and the functions that read them live in glass_material.cpp, so a tuning change rebuilds one file.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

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
    // dsk_surface_v1 liquid [3]: how far the tint thickens toward opaque over a bright backdrop (densityOver).
    float dense = 0.0F;

    bool operator==(const Material&) const = default;
  };

  // Glass under a surface that paints its own fill: the backdrop blur alone, no tint, rim or lens.
  inline constexpr Material kBlurOnly{.tint = 0.0F};

  struct BackdropSample {
    float mean;
    float darkest;
    float brightest;
  };


  // The ink on a glass shape: White over a dark backdrop; Dark over a bright one, on a light tint thick enough for it
  // over the backdrop's darkest part.
  enum class Ink : std::uint8_t { White, Dark };

  // The ink over a backdrop whose median luminance is `median`. The first measurement splits at kInkSplit; a measured
  // ink holds until the median leaves kInkBand.
  [[nodiscard]] Ink inkOver(std::optional<Ink> current, float median) noexcept;
  extern const float kInkSplit;
  extern const float kInkBand[2];
  // A backdrop that crosses toward the other ink flips it this long after it first crossed, so a one-probe spike never
  // flips; the ink then crosses on spring.adapt.
  inline constexpr int kInkFlipHoldMs = 150;

  // out = in * (a - b * luma), per pixel, in display-encoded values.
  struct Transmission {
    float a;
    float b;
  };
  [[nodiscard]] Transmission transmission(float tint, bool increaseContrast = false) noexcept;
  // How much a backdrop threatens white ink (0 to 1): its brightest spot, raised to 1 by detail. Drives the text halo
  // and the surface shadow.
  [[nodiscard]] float shadowStrength(float darkest, float brightest) noexcept;
  // Large glass under white ink (sheets, Control Center pieces) thickens its tint with the backdrop: none up to
  // kDensityLuminance[0] of shadowStrength, full from kDensityLuminance[1], kPanelDense of the way to opaque at full.
  [[nodiscard]] float densityOver(float strength) noexcept;
  [[nodiscard]] inline float denser(float alpha, float dense, float density) noexcept {
    return alpha + (1.0F - alpha) * dense * density;
  }
  extern const float kDensityLuminance[2];
  extern const float kPanelDense;
  extern const float kHaloRadius;
  // Least alpha of label_2 ink on glass: secondary lines stay near-white, as in the reference photos.
  extern const float kGlassLabel2;
  // Opacity limits for the coverage mask under white ink.
  extern const float kHaloOpacity[2];
  // Glass shapes of one surface with the same material join by a smooth union within this many logical px, so shapes
  // that move together merge and split like one liquid (gaps under about half of it bridge).
  extern const float kMergeReach;
  // Glass rims within this many logical px of the pointer turn their key light toward it.
  extern const float kPointerLightReach;
  // Clarity 0 blurs at full size, 1 not at all.
  [[nodiscard]] constexpr float blurStrength(float clarity) noexcept { return 1.0F - clarity; }

  struct Settings {
    float tint = 0.35F;
    float frost = 1.0F;
    // Specular edge of every style and its pointer light (appearance.edge_reflection).
    bool edgeReflection = true;
    // Liquid Tint (appearance.liquid_tint), on the Tint scale.
    float liquidTint = 0.5F;
    // Liquid Blur (appearance.liquid_blur): 0 Soft, 1 Strong (kLiquidClarity).
    float liquidBlur = 0.375F;
    // Liquid Lens (appearance.liquid): 0 Subtle, 0.5 the design values, 1 Strong.
    float lens = 0.5F;
    bool reduceTransparency = false;

    bool operator==(const Settings&) const = default;
  };

  [[nodiscard]] Material windowMaterial(const Settings& settings, bool light) noexcept;
  [[nodiscard]] float referenceOpacity(Kind kind, bool light) noexcept;

  // The material of `kind` for `settings`. light: the glass takes the light curve (a light scheme surface whose tone is
  // Scheme).
  [[nodiscard]] Material material(Kind kind, const Settings& settings, bool light) noexcept;

  // Shell popovers (menus, tooltips, window previews): the island glass; outside Liquid with the menu blur, so the backdrop does not
  // show through their text; the lens bends that blurred backdrop at the bezel.
  [[nodiscard]] Material popover(const Settings& settings, bool light) noexcept;

  // Thick glass under content sheets (rulebook 5.1, 5.2): the sheet's frosted blur, no lens, tint at least tint_thick
  // (referenceOpacity of a sheet) whatever the style. Liquid stays on the control layer (bar, island, dock, menus).
  [[nodiscard]] Material content(const Settings& settings, bool light) noexcept;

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

  // The shadow strength (shadowStrength) of a glass surface glides to each new target over kAdaptFadeMs and ignores
  // moves within kAdaptDeadband, so its surface shadow and text halo neither jump nor pulse over video.
  // kAdaptFadeMs stays constexpr: callers derive constexpr steps from it.
  extern const float kAdaptDeadband;
  inline constexpr int kAdaptFadeMs = 600;

} // namespace glass
