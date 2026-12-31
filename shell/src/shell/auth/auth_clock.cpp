#include "shell/auth/auth_clock.h"

#include "core/files/resource_paths.h"
#include "render/text/font_registry.h"
#include "shell/auth/greeting_style.h"
#include "shell/auth/lock_ink.h"
#include "time/time_format.h"

#include <algorithm>
#include <ctime>
#include <format>
#include <unordered_map>

// A bundled lock font is registered on first use, not at start, so the start budget pays nothing.
std::string lockFontFamily(std::string_view file, std::string_view family) {
  if (file.empty()) {
    return std::string(family);
  }
  // Each bundled font file registers once per process.
  static std::unordered_map<std::string, std::string> families;
  const std::string key(file);
  if (const auto it = families.find(key); it != families.end()) {
    return it->second;
  }
  std::string registered = text::registerFontFile(paths::assetPath("fonts/lock/" + key));
  if (registered.empty()) {
    registered = std::string(family);
  }
  families.emplace(key, registered);
  return registered;
}

std::string clockFontFamily(const ClockStyle& clock) { return lockFontFamily(clock.file, clock.family); }

void fillAuthLogo(AuthColumn::State& state, const AuthLogoOptions& options) {
  state.logo = options.enabled;
  state.logoPlay = options.play;
  state.logoPeeks = options.peeks;
  state.logoMotion = options.motion;
  state.logoWaiting = options.waiting;
}

void fillAuthGreeting(AuthColumn::State& state, const AuthGreetingOptions& options) {
  state.greetingText = options.enabled ? greetingTextClean(options.text) : std::string{};
  if (state.greetingText.empty()) {
    return;
  }
  const GreetingFont& font = greetingFontById(options.font);
  state.greetingFamily = lockFontFamily(font.file, font.family);
  state.greetingWeight = font.weight;
  state.greetingSize = font.size;
  state.greetingDevanagari = {};
  if (greetingHasDevanagari(state.greetingText)) {
    const GreetingDevanagari& face = font.devanagari;
    state.greetingDevanagari = {
        .family = lockFontFamily(face.file, face.family),
        .language = std::string(face.language),
        .weight = face.weight,
        .scale = face.size / font.size
    };
  }
  state.greetingAnimation = greetingAnimationFromName(options.animation);
  state.greetingFade = options.after == "fade";
  state.greetingMotion = options.motion;
  state.greetingPlay = options.play;
  state.greetingWaiting = options.waiting;
}

void fillAuthClock(
    AuthColumn::State& state, const AuthClockOptions& options, std::uint32_t gradientFrom, std::uint32_t gradientTo
) {
  state.time = formatLocalTime("%H:%M");
  const ClockStyle& clock = clockStyleById(options.style);
  const std::time_t now = std::time(nullptr);
  std::tm local{};
  localtime_r(&now, &local);
  state.clockLines = clockLines(clock, local, {.h24 = options.h24, .seconds = options.seconds, .stacked = options.stacked});
  state.clockFamily = clockFontFamily(clock);
  state.clockWeight = clockWeightFor(clock, options.axes, local.tm_sec);
  state.clockTracking = clock.tracking;
  state.clockStroke = clock.stroke;
  if (clock.gradient || options.color == "gradient") {
    state.clockGradientFrom = gradientFrom;
    state.clockGradientTo = gradientTo;
  }
  if (options.color == "accent") {
    state.clockInk = Tokens::schemeDark.accentText;
  } else if (options.color == "wallpaper") {
    state.clockInk = gradientFrom;
  } else if (Color own; options.color.starts_with('#') && tryParseHexColor(options.color, own)) {
    state.clockInk = packRgba(withAlpha(own, 1.0F));
  }
  state.clockVariations = clockVariationsFor(clock, options.axes);
  if (clock.breatheWidth && options.motion && options.axes.width <= 0) {
    state.clockVariations += std::format("{}wdth={}", state.clockVariations.empty() ? "" : ",",
                                         clockBreathWidth(clock, local.tm_sec));
  }
  state.clockBreathes = clockWeightFor(clock, options.axes, 0) != clockWeightFor(clock, options.axes, 59)
      || (clock.breatheWidth && options.motion && options.axes.width <= 0);
  state.clockTint = options.material == "tint";
  state.clockGlass = options.material == "glass";
  state.clockFrost = static_cast<float>(std::clamp(options.frost, 0, 100)) / 100.0F;
  state.clockStretch = clock.stretch;
  state.clockMorph = clock.morph && options.motion;
  // The caret stays on without motion; with motion it blinks once a second.
  state.clockCaret = clock.caret && (!options.motion || local.tm_sec % 2 == 0);
  state.clockNeon = clock.neon;
  state.clockSplit = clock.splitOutline;
  state.clockGhost = clock.ghost;
  state.orbit = clock.layout == ClockLayout::Orbit;
  if (clock.layout == ClockLayout::WordGrid) {
    state.wordGridLit = clockWordGridLit(local);
  }
  state.clockTwoTone = clock.twoTone;
  state.flip = clock.layout == ClockLayout::Flip;
  if (clock.live && !options.seconds) {
    state.liveSeconds = std::format("{:02}", local.tm_sec);
  }
  if (clock.layout == ClockLayout::Analog || clock.layout == ClockLayout::Orbit) {
    state.analogHour = local.tm_hour;
    state.analogMinute = local.tm_min;
  }
  state.date = formatLocalTime("%A, %-d %B");
}
