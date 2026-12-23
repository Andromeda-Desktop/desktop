#pragma once

// Shell glass by role (rulebook 5.2). Lengths are logical px; tones are encoded sRGB, 0 to 1.

#include <cstdint>

namespace glass {

  // Clock is glass that is read itself, cut to the shape of digits: its black range is the light glass.
  enum class Role : std::uint8_t { Bar, Dock, Module, Menu, Panel, Notice, Tip, Clock };
  inline constexpr int kRoleCount = 8;

  // The longest short side of a bar island or pill at rest; bar glass past it has opened into a card.
  inline constexpr float kBarSide = 64.0F;

  // White ink on dark glass, or black ink on light glass.
  enum class Ink : std::uint8_t { White, Black };

  // Where a role's ink comes from: what lies behind the glass, the colour scheme, or neither (always white).
  [[nodiscard]] constexpr bool followsBackdrop(Role role) noexcept { return role == Role::Bar || role == Role::Dock; }
  [[nodiscard]] constexpr bool followsScheme(Role role) noexcept {
    return !followsBackdrop(role) && role != Role::Module;
  }

  // The dsk elevation of a role's shadow: 1 is the float plane (tokens elevation.e2), 2 the over plane (elevation.e3).
  [[nodiscard]] constexpr int shadowLevel(Role role) noexcept { return followsScheme(role) ? 2 : 1; }

  struct Range {
    float lo = 0.0F;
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
    // How much the role's drop shadow already marks the edge: the dark line weakens with it.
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
    bool edgeLight = true;
    bool reduceTransparency = false;
    bool increaseContrast = false;

    bool operator==(const RoleSettings&) const = default;
  };

  [[nodiscard]] Recipe recipe(Role role, const RoleSettings& settings) noexcept;
  [[nodiscard]] Recipe mix(const Recipe& a, const Recipe& b, float t) noexcept;

  // The brightness the glass shows for a backdrop of brightness `in`. The shader draws the same formula.
  [[nodiscard]] float tone(const Range& range, Ink ink, float in) noexcept;

  // Alpha of secondary text on glass.
  [[nodiscard]] constexpr float secondaryAlpha(Ink ink) noexcept { return ink == Ink::White ? 0.88F : 0.84F; }

  // The lowest WCAG contrast text of `alpha` can have on this range, over any neutral backdrop.
  [[nodiscard]] float worstContrast(const Range& range, Ink ink, float alpha) noexcept;

  // Bar and dock only. `bright` is the brightness that four fifths of the surface's backdrop exceed.
  [[nodiscard]] Ink nextInk(Ink current, float bright) noexcept;

  // Clock only: the glass that stands out from a backdrop of mean brightness `backdrop`; light glass is Ink::Black.
  [[nodiscard]] Ink nextClockGlass(Ink current, float backdrop) noexcept;

} // namespace glass
