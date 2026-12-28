#pragma once

#include "config/enum_option.h"

#include <cstdint>
#include <string>

struct Config;

// What opens the on-screen keyboard by itself: nothing, a finger (or pen) on a text field, or also a click.
enum class OnScreenKeyboardOpen : std::uint8_t { Never, Touch, Click };

constexpr EnumOption<OnScreenKeyboardOpen> kOnScreenKeyboardOpens[] = {
    {OnScreenKeyboardOpen::Never, "never", "settings.schema.on-screen-keyboard.open.never"},
    {OnScreenKeyboardOpen::Touch, "touch", "settings.schema.on-screen-keyboard.open.touch"},
    {OnScreenKeyboardOpen::Click, "click", "settings.schema.on-screen-keyboard.open.click"},
};

// Whether a press on a password field of the lock or login screen opens it: a finger's, with Click a mouse's too.
[[nodiscard]] constexpr bool opensOnPress(OnScreenKeyboardOpen open, bool touch) noexcept {
  switch (open) {
  case OnScreenKeyboardOpen::Never:
    return false;
  case OnScreenKeyboardOpen::Touch:
    return touch;
  case OnScreenKeyboardOpen::Click:
    break;
  }
  return true;
}

// [on_screen_keyboard]
// The on-screen keyboard (shell/osk): on the lock and login screens and over apps.
struct OnScreenKeyboardConfig {
  bool enabled = true;
  std::string design = "deck";  // deck | pocket
  std::string look = "backlit"; // backlit | clear
  OnScreenKeyboardOpen open = OnScreenKeyboardOpen::Touch;

  bool operator==(const OnScreenKeyboardConfig&) const = default;
};

// The keyboard settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const OnScreenKeyboardConfig& onScreenKeyboardSettings(const Config& config);
