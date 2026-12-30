#include "glass_role.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace glass {

  namespace {
    constexpr std::array<Recipe, kRoleCount> kRecipes{{
        {.white = {.08F, .50F, 1.6F, 1.75F},.black = {.42F, .96F, 1.8F, 1.2F}, .blur = 4.5F, .bezel = 13, .bend = 100, .rim = 1, .shadow = .10F},
        {.white = {.05F, .60F, 1.35F, 1.75F},.black = {.36F, .97F, 1.7F, 1.2F}, .blur = 4.8F, .bezel = 13, .bend = 100, .rim = 1, .shadow = .10F},
        {.white = {.08F, .56F, 1.6F, 1.75F},.black = {.42F, .96F, 1.8F, 1.2F}, .blur = 3.0F, .bezel = 13, .bend = 100, .rim = 1, .shadow = .10F},
        {.white = {.07F, .50F, 1.35F, 1.8F},.black = {.50F, .98F, 1.35F, 1.4F}, .blur = 3.6F, .bezel = 13, .bend = 100, .rim = 1, .shadow = .26F},
        {.white = {.07F, .49F, 1.35F, 1.8F},.black = {.52F, .98F, 1.35F, 1.4F}, .blur = 4.4F, .bezel = 20, .bend = 130, .rim = 1, .shadow = .30F},
        {.white = {.09F, .42F, 1.4F, 1.75F},.black = {.60F, .98F, 1.4F, 1.4F}, .blur = 5.7F, .bezel = 13, .bend = 80, .rim = .9F, .shadow = .26F},
        {.white = {.15F, .20F, 1.0F, 1.0F}, .black = {.93F, .97F, 1.0F, 1.0F}, .blur = 16.0F, .bezel = 0, .bend = 0, .rim = .35F, .shadow = .22F},
        {.white = {.02F, .31F, 1.35F, 2.2F}, .black = {.54F, 1.65F, 1.50F, .80F}, .blur = 4.0F, .bezel = 10, .bend = 100, .rim = 1.6F, .shadow = .18F},
    }};

    // The dark glass of a role that chooses at open, with all its smoke.
    constexpr Range smoky(Role role) noexcept {
      switch (role) {
      case Role::Menu:
        return {.07F, .37F, 2.5F, 1.8F};
      case Role::Panel:
        return {.07F, .36F, 2.5F, 1.8F};
      case Role::Notice:
        return {.09F, .34F, 2.2F, 1.75F};
      default:
        return kRecipes[static_cast<std::size_t>(role)].white;
      }
    }
    // The frosted end of the Tint slider.
    constexpr Range kFrostedWhite{.11F, .30F, 1.6F, 1.6F};
    constexpr Range kFrostedBlack{.78F, .97F, 1.6F, 1.6F};
    constexpr float kFrostedBlur = 16.0F;
    constexpr float kInk[2] = {1.0F, 20.0F / 255.0F};
    constexpr float kHighContrast = 4.5F;
    constexpr float kToBlack = 0.74F;
    constexpr float kToWhite = 0.62F;
    // Clock glass changes this far past the brightness where light and dark glass stand out equally: further than the
    // minute's digits, which are never as wide as the last ones, move the mean under them.
    constexpr float kClockHysteresis = 0.045F;
    // Smoke comes in from here and is all there at kToBlack.
    constexpr float kSmokeFrom = 0.58F;
    // From this tint on the glass counts as frosted, a material of the colour scheme.
    constexpr float kFrostedFrom = 0.5F;

    Range mix(const Range& a, const Range& b, float t) noexcept {
      return {std::lerp(a.lo, b.lo, t), std::lerp(a.hi, b.hi, t), std::lerp(a.curve, b.curve, t), std::lerp(a.chroma, b.chroma, t)};
    }

    float linear(float v) noexcept { return v <= 0.04045F ? v / 12.92F : std::pow((v + 0.055F) / 1.055F, 2.4F); }

    float slider(float v) noexcept { return std::exp2(2.0F * std::clamp(v, 0.0F, 1.0F) - 1.0F); }

    // The contrast of glass over a plain backdrop of brightness `v` with that backdrop.
    float standsOut(const Range& range, Ink ink, float v) noexcept {
      const float a = linear(tone(range, ink, v)) + 0.05F;
      const float b = linear(std::clamp(v, 0.0F, 1.0F)) + 0.05F;
      return std::max(a, b) / std::min(a, b);
    }

    // Moves the bound the ink must not meet until secondary text holds kHighContrast.
    void tighten(Range& range, Ink ink) noexcept {
      for (int i = 0; i < 100 && worstContrast(range, ink, secondaryAlpha(ink)) < kHighContrast; ++i) {
        if (ink == Ink::White) {
          range.hi -= 0.005F;
          range.lo = std::min(range.lo, range.hi);
        } else {
          range.lo += 0.005F;
          range.hi = std::max(range.lo, range.hi);
        }
      }
    }
  } // namespace

  float tone(const Range& range, Ink ink, float in) noexcept {
    const float v = std::clamp(in, 0.0F, 1.0F);
    const float span = range.hi - range.lo;
    const float out = ink == Ink::White ? range.lo + span * (1.0F - std::pow(1.0F - v, range.curve))
                                        : range.hi - span * (1.0F - std::pow(v, range.curve));
    return std::min(out, 1.0F);
  }

  std::array<float, 3> face(const Range& range, Ink ink, const std::array<float, 3>& in) noexcept {
    const float v = 0.2126F * in[0] + 0.7152F * in[1] + 0.0722F * in[2];
    const float shown = tone(range, ink, v);
    const float room = ink == Ink::White ? (shown - range.lo) / std::max(v, 0.02F)
                                         : (range.hi - shown) / std::max(1.0F - v, 0.02F);
    const float chroma = range.chroma * std::clamp(room, 0.0F, 1.0F);
    std::array<float, 3> out{};
    for (std::size_t i = 0; i < out.size(); ++i) {
      out[i] = std::clamp(shown + (in[i] - v) * chroma, 0.0F, 1.0F);
    }
    return out;
  }

  float worstContrast(const Range& range, Ink ink, float alpha) noexcept {
    const float glass = ink == Ink::White ? range.hi : range.lo;
    const float text = std::lerp(glass, kInk[static_cast<int>(ink)], alpha);
    const float a = linear(text) + 0.05F;
    const float b = linear(glass) + 0.05F;
    return std::max(a, b) / std::min(a, b);
  }

  Recipe mix(const Recipe& a, const Recipe& b, float t) noexcept {
    t = std::clamp(t, 0.0F, 1.0F);
    return {
        .white = mix(a.white, b.white, t), .black = mix(a.black, b.black, t), .blur = std::lerp(a.blur, b.blur, t),
        .bezel = std::lerp(a.bezel, b.bezel, t), .bend = std::lerp(a.bend, b.bend, t), .rim = std::lerp(a.rim, b.rim, t),
        .shadow = std::lerp(a.shadow, b.shadow, t), .solid = a.solid && b.solid
    };
  }

  Recipe recipe(Role role, const RoleSettings& settings, float smoke) noexcept {
    Recipe r = kRecipes[static_cast<std::size_t>(role)];
    // Solid glass shows no backdrop to darken.
    r.white = mix(r.white, smoky(role), settings.reduceTransparency ? 0.0F : std::clamp(smoke, 0.0F, 1.0F));
    if (role != Role::Tip) {
      const float t = std::clamp(settings.tint, 0.0F, 1.0F);
      r.white = mix(r.white, kFrostedWhite, t);
      r.black = mix(r.black, kFrostedBlack, t);
      r.blur = std::lerp(r.blur, kFrostedBlur, t);
    }
    r.blur *= slider(settings.blur);
    r.bend *= settings.lens <= 0.0F ? 0.0F : slider(settings.lens);
    // The rim is what tells the clock's thin strokes from the backdrop: it is whole at the setting's default.
    r.rim *= std::clamp(settings.edgeLight * (role == Role::Clock ? 2.0F : 1.0F), 0.0F, 1.0F);
    if (settings.increaseContrast) {
      tighten(r.white, Ink::White);
      tighten(r.black, Ink::Black);
    }
    if (settings.reduceTransparency) {
      // The tone the glass has over a middle grey backdrop, over any backdrop.
      const float white = tone(r.white, Ink::White, 0.2F);
      const float black = tone(r.black, Ink::Black, 0.9F);
      r.white = {white, white, 1.0F, 0.0F};
      r.black = {black, black, 1.0F, 0.0F};
      r.blur = r.bezel = r.bend = 0.0F;
      r.solid = true;
    }
    return r;
  }

  Ink nextInk(Ink current, float bright) noexcept {
    if (bright >= kToBlack) {
      return Ink::Black;
    }
    return bright <= kToWhite ? Ink::White : current;
  }

  Ink nextClockGlass(Ink current, float backdrop, const Recipe& recipe) noexcept {
    const float at = backdrop + (current == Ink::White ? kClockHysteresis : -kClockHysteresis);
    return standsOut(recipe.black, Ink::Black, at) >= standsOut(recipe.white, Ink::White, at) ? Ink::Black : Ink::White;
  }

  float smoke(float bright) noexcept {
    return std::clamp((bright - kSmokeFrom) / (kToBlack - kSmokeFrom), 0.0F, 1.0F);
  }

  std::optional<Ink> openInk(bool lightScheme, const RoleSettings& settings) noexcept {
    if (!lightScheme) {
      return Ink::White;
    }
    if (settings.reduceTransparency || settings.tint >= kFrostedFrom) {
      return Ink::Black;
    }
    return std::nullopt;
  }

} // namespace glass
