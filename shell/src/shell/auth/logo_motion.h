#pragma once

#include <array>
#include <cstdint>
#include <optional>

// The Andromeda logo's motion on the lock and login screens: the logo's eye bounces in from the left and lands on the
// A's crossbar, and the landing sets the galaxy ring spinning until everything settles into the finished logo. The
// login screen's version starts with the eye peeking over the bottom, then the top edge of the screen.
//
// Pure functions of time. Lengths are units of the logo's own 512 x 512 artwork, y down; times are milliseconds.

// A soft ring where the eye touched the ground or the crossbar.
struct LogoRipple {
  float x = 0.0F;
  float y = 0.0F;
  float w = 0.0F;
  float line = 0.0F;
  float alpha = 0.0F;
};

struct LogoSpeck {
  float x = 0.0F;
  float y = 0.0F;
  float r = 0.0F;
  float alpha = 0.0F;
};

struct LogoFrame {
  // How far each part has faded in, or (draw) how much of the A is drawn, from its feet up.
  float base = 1.0F;
  float baseScale = 1.0F;
  float baseY = 0.0F;
  float draw = 1.0F;
  float glow = 1.0F;
  float core = 1.0F;
  float flash = 0.0F;
  // The A under the eye's weight: its top sinks, its feet spread.
  float dip = 0.0F;
  float splay = 0.0F;
  // The eye: centre, size of the black visor, turn in degrees, opacity, shadow.
  float eyeX = 256.0F;
  float eyeY = 328.0F;
  float eyeW = 212.0F;
  float eyeH = 92.0F;
  float eyeTurn = 0.0F;
  float eyeAlpha = 1.0F;
  float shadow = 0.0F;
  // 1 = open pupils (`lid` of their height, looking towards lookX / lookY), 0 = the logo's closed smile.
  float open = 0.0F;
  // 1 = the closed eyes are straight lines, shut tight, and not the smile (lock_eye.h).
  float flat = 0.0F;
  float lid = 0.0F;
  float lookX = 0.0F;
  float lookY = 0.0F;
  // A glint crossing the visor, 0..1; none outside.
  float sheen = -1.0F;
  // The ring: turn (radians), size, tilt (degrees), squish, opacity, the landing's light, and the light running round
  // it.
  float spin = 0.0F;
  float form = 1.0F;
  float tilt = -22.0F;
  float squish = 0.42F;
  float ring = 1.0F;
  float burst = 0.0F;
  float kick = 0.0F;
  float comet = 0.0F;
  float cometAlpha = 0.0F;
  // 1 = the finished logo picture covers all of the above.
  float final = 1.0F;

  std::array<LogoRipple, 2> ripples{};
  // Stardust thrown up by the last touches.
  static constexpr int kMaxSpecks = 32;
  std::array<LogoSpeck, kMaxSpecks> specks{};
  int speckCount = 0;
};

// The eye looking over the bottom or top edge of the screen, near its left corner.
struct LogoPeek {
  bool top = false;
  // The eye's middle, measured in from that edge.
  float inset = 0.0F;
  float lid = 1.0F;
  float lookX = 0.0F;
  float lookY = 0.0F;
};
// Its middle's distance from the left edge of the screen.
inline constexpr float kLogoPeekX = 178.0F;

// A key, a touch or the unlock ends a play: everything on screen eases into the finished logo over this long.
inline constexpr float kLogoHurryMs = 200.0F;
// Reduce Motion: the finished logo only fades in.
inline constexpr float kLogoFadeInMs = 300.0F;

[[nodiscard]] float logoDurationMs(bool peeks) noexcept;
// The greeting under the clock starts here, so it is written while the A draws itself.
[[nodiscard]] float logoGreetingMs(bool peeks) noexcept;
[[nodiscard]] LogoFrame logoFrameAt(bool peeks, float ms) noexcept;
// Nothing while no edge shows the eye, and never without `peeks`.
[[nodiscard]] std::optional<LogoPeek> logoPeekAt(bool peeks, float ms) noexcept;
// `from`, `ms` into the hurry.
[[nodiscard]] LogoFrame logoHurried(const LogoFrame& from, float ms) noexcept;
[[nodiscard]] LogoPeek logoPeekHurried(const LogoPeek& from, float ms) noexcept;
