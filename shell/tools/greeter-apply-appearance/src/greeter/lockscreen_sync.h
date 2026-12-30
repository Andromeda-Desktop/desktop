#pragma once

#include "protocols/toml.h"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

// The [lockscreen] table of the greeter's sync.toml: one parser for the apply helper and the greeter launcher.
namespace greeter::config {

  struct GreeterLockscreen {
    std::string theme;
    std::string layout;
    std::string clockStyle;
    std::string clockSize; // "" | s | m | l | xl | fill
    std::string clockPlace; // "" | x,y in thousandths of the screen
    bool clockFormat24h = true;
    bool clockSeconds = false;
    bool clockStacked = false;
    bool clockDepth = true;
    // Font axes; 0 (round -1) = the style's own value.
    int clockWeight = 0;  // 0 | 100..1000
    int clockWidth = 0;   // 0 | 50..200
    int clockRound = -1;  // -1..100
    int clockSlant = 0;   // 0..15 degrees
    std::string clockMaterial = "solid"; // solid | glass | tint
    int clockFrost = 0;                  // 0..100
    std::string clockColor = "white";    // white | accent | wallpaper | gradient
    bool clockMotion = true;
    // The lock clock's gradient ink, "#rrggbb"; empty = not synced.
    std::string clockInkFrom;
    std::string clockInkTo;
    double blurIntensity = 0.5; // 0..1
    double tintIntensity = 0.3; // 0..1
    // The Andromeda logo above the clock; the login screen plays it once.
    bool logo = true;
    // The lock screen greeting; the login screen plays it once when greetingOnStartup.
    bool greeting = false;
    std::string greetingText;                // one line, at most kGreetingTextBytes
    std::string greetingFont = "flowing";    // a font id
    std::string greetingAnimation = "write"; // an animation id
    std::string greetingAfter = "stay";      // stay | fade
    bool greetingOnStartup = true;
    // The on-screen keyboard: its button shows, its design, its look and what opens it by itself.
    bool keyboard = true;
    std::string keyboardDesign = "deck"; // deck | pocket
    std::string keyboardLook = "soft";   // soft | dots
    std::string keyboardOpen = "touch";  // never | touch | click
    // The shell's language as a catalog tag ("ne", "zh-Hans"); empty = the system language.
    std::string language;
    // The shell's accessibility.ui_scale, 0.75..1.5; empty in a file synced before it was sent.
    std::optional<double> uiScale;
  };
  // 24 characters of at most 8 bytes each (a base and its marks).
  inline constexpr std::size_t kGreetingTextBytes = 192;
  [[nodiscard]] bool isSafeLockscreenId(std::string_view id);
  [[nodiscard]] bool isSafeLanguageTag(std::string_view tag);
  [[nodiscard]] bool isValidLockscreen(const GreeterLockscreen& lockscreen);

  // A table with a wrong type or out-of-range value is dropped whole (nullopt), so the greeter keeps its defaults.
  [[nodiscard]] std::optional<GreeterLockscreen> parseLockscreen(const toml::table& root, const std::filesystem::path& path);

} // namespace greeter::config
