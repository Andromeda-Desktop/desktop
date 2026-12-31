#pragma once

#include "shell/auth/auth_column.h"
#include "shell/auth/clock_style.h"

#include <cstdint>
#include <string>
#include <string_view>

// Font family of a bundled lock font (`file` under assets/fonts/lock, registered on first use); empty file = `family`.
[[nodiscard]] std::string lockFontFamily(std::string_view file, std::string_view family);
// Font family of a clock style; registers its bundled font file on first use.
[[nodiscard]] std::string clockFontFamily(const ClockStyle& clock);

struct AuthClockOptions {
  std::string_view style; // clock style id (clock_style.h)
  bool h24 = true;
  bool seconds = false;
  // lockscreen.clock_stacked: the hours over the minutes.
  bool stacked = false;
  ClockAxisValues axes;
  // lockscreen.clock_color: white | accent | wallpaper (gradientFrom) | gradient (every style) | #rrggbb; else white.
  std::string_view color;
  // lockscreen.clock_material: solid | tint | glass (the compositor draws glass in the digit shapes, clockGlassMask).
  std::string_view material;
  // lockscreen.clock_frost: glass from 0, clear, to 100, frosted.
  int frost = 0;
  // lockscreen.clock_motion and not Reduce Motion: morph, breathing width and the caret blink run.
  bool motion = true;
};

// Clock lines, font, effects and date of a clock style at the current local time (lock screen, its editor, greeter).
void fillAuthClock(
    AuthColumn::State& state, const AuthClockOptions& options, std::uint32_t gradientFrom, std::uint32_t gradientTo
);

struct AuthGreetingOptions {
  // lockscreen.greeting; off = no greeting.
  bool enabled = false;
  std::string_view text;
  std::string_view font;      // greeting_style.h font id
  std::string_view animation; // write | rise | blur | type | shimmer
  std::string_view after;     // stay | fade
  // Not under Reduce Motion or power saver: the greeting plays; else it shows at rest.
  bool motion = true;
  // Bumped each time the greeting should play.
  std::uint32_t play = 0;
  // A play is on its way: hidden until `play` moves.
  bool waiting = false;
};

struct AuthLogoOptions {
  // lockscreen.logo; off = no logo.
  bool enabled = false;
  // Not under Reduce Motion or power saver: the logo plays; else it fades in.
  bool motion = true;
  // The eye first peeks over the edges of the screen (the login screen).
  bool peeks = false;
  // Bumped each time the logo should play.
  std::uint32_t play = 0;
  // A play is on its way: hidden until `play` moves.
  bool waiting = false;
};

// The logo fields of the auth column state (lock screen, its editor, greeter).
void fillAuthLogo(AuthColumn::State& state, const AuthLogoOptions& options);

// The greeting fields of the auth column state (lock screen, its editor, greeter).
void fillAuthGreeting(AuthColumn::State& state, const AuthGreetingOptions& options);
