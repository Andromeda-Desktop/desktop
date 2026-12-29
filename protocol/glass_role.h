#pragma once

// Shell glass by role (rulebook 5.2). Lengths are logical px; tones are encoded sRGB, 0 to 1.

#include <array>
#include <cstdint>
#include <optional>

namespace glass {

  // Clock is glass that is read itself, cut to the shape of digits: its black range is the light glass.
  enum class Role : std::uint8_t { Bar, Dock, Module, Menu, Panel, Notice, Tip, Clock };
  inline constexpr int kRoleCount = 8;

  // The longest short side of a bar island or pill at rest; bar glass past it has opened into a card.
  inline constexpr float kBarSide = 64.0F;

  // White ink on dark glass, or black ink on light glass.
  enum class Ink : std::uint8_t { White, Black };

  // Where a role's ink comes from. Bar and dock follow what lies behind them all the time; glass that opens over the
  // desktop looks once, as it opens, for its ink (openInk) and its smoke; a tooltip follows the colour scheme; a module
  // is always white.
  [[nodiscard]] constexpr bool followsBackdrop(Role role) noexcept { return role == Role::Bar || role == Role::Dock; }
  [[nodiscard]] constexpr bool choosesAtOpen(Role role) noexcept {
    return role == Role::Menu || role == Role::Panel || role == Role::Notice;
  }
  [[nodiscard]] constexpr bool followsScheme(Role role) noexcept { return role == Role::Tip; }

  // The dsk elevation of a role's shadow: 1 is the float plane (tokens elevation.e2), 2 the over plane (elevation.e3).
  [[nodiscard]] constexpr int shadowLevel(Role role) noexcept {
    return choosesAtOpen(role) || followsScheme(role) ? 2 : 1;
  }

  struct Range {
    float lo = 0.0F;
    // Past 1 the line is steeper than the range: the tone stops at white.
    float hi = 1.0F;
    // 1 is a straight line; above 1 the glass eases into the bound its ink must not meet.
    float curve = 1.0F;
    // Colour boost before the range compresses it.
    float chroma = 1.0F;

    bool operator==(const Range&) const = default;
  };

  struct Recipe {
    Range white;
    Range black;
    // Gaussian sigma of the backdrop blur.
    float blur = 0.0F;
    // Width of the bent edge, and how far it bends the backdrop. The face inside it is flat.
    float bezel = 0.0F;
    float bend = 0.0F;
    // Strength of the light and dark lines on the edge.
    float rim = 0.0F;
    // How much the role's drop shadow already marks the edge: the dark line weakens with it. Glass cut to a shape has
    // no dark line, and this is the strength of the soft shadow it casts round itself.
    float shadow = 0.0F;
    bool solid = false;

    [[nodiscard]] const Range& range(Ink ink) const noexcept { return ink == Ink::White ? white : black; }
    bool operator==(const Recipe&) const = default;
  };

  struct RoleSettings {
    // 0 the clearest glass, 1 frosted.
    float tint = 0.0F;
    // 0.5 is each role's own value; 0 halves it, 1 doubles it.
    float blur = 0.5F;
    float lens = 0.5F;
    // 0 no light on the edge, 1 the brightest.
    float edgeLight = 0.5F;
    bool reduceTransparency = false;
    bool increaseContrast = false;

    bool operator==(const RoleSettings&) const = default;
  };

  // `smoke` (0 to 1) deepens the dark glass of a role that chooses at open.
  [[nodiscard]] Recipe recipe(Role role, const RoleSettings& settings, float smoke = 0.0F) noexcept;
  [[nodiscard]] Recipe mix(const Recipe& a, const Recipe& b, float t) noexcept;

  // The brightness the glass shows for a backdrop of brightness `in`. The shader draws the same formula.
  [[nodiscard]] float tone(const Range& range, Ink ink, float in) noexcept;
  // The same for a colour: its brightness goes through tone, its colour keeps the share the range has room for.
  [[nodiscard]] std::array<float, 3> face(const Range& range, Ink ink, const std::array<float, 3>& in) noexcept;

  // Alpha of secondary text on glass.
  [[nodiscard]] constexpr float secondaryAlpha(Ink ink) noexcept { return ink == Ink::White ? 0.88F : 0.84F; }

  // The lowest WCAG contrast text of `alpha` can have on this range, over any neutral backdrop.
  [[nodiscard]] float worstContrast(const Range& range, Ink ink, float alpha) noexcept;

  // `bright` is the brightness that four fifths of the surface's backdrop exceed.
  [[nodiscard]] Ink nextInk(Ink current, float bright) noexcept;

  // Text with no glass under it (a bare bar): its ink over a backdrop of mean brightness `backdrop`, black past `flip`
  // (tokens bar_scrim.ink_flip). It takes no account of the ink before, so one wallpaper always gets one ink; a change
  // waits in the compositor instead, which reports a brightness on the other side of `flip` only once it lasts.
  [[nodiscard]] constexpr Ink bareInk(float backdrop, float flip) noexcept {
    return backdrop > flip ? Ink::Black : Ink::White;
  }

  // Clock only: the glass that stands out from a backdrop of mean brightness `backdrop`; light glass is Ink::Black.
  [[nodiscard]] Ink nextClockGlass(Ink current, float backdrop, const Recipe& recipe) noexcept;

  // How much smoke dark glass takes over such a backdrop: none over pictures and mixed places, which keep their light
  // in the glass, all of it where nearly everything is bright and the glass would turn a flat grey.
  [[nodiscard]] float smoke(float bright) noexcept;

  // The ink of glass that chooses at open, where the settings alone decide it. Empty: clear glass in the light scheme,
  // which takes nextInk(Ink::White, bright) of what it opens over.
  [[nodiscard]] std::optional<Ink> openInk(bool lightScheme, const RoleSettings& settings) noexcept;

} // namespace glass
