#include "greeter/lockscreen_sync.h"

#include "core/log.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <system_error>

namespace greeter::config {

  namespace {
    constexpr Logger kLog("greeter-config");
  } // namespace

  bool isSafeLockscreenId(std::string_view id) {
    return id.size() <= 32 && std::ranges::all_of(id, [](char c) {
             return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
           });
  }

  // It names a catalog file, so nothing but letters, digits and '-' may pass.
  bool isSafeLanguageTag(std::string_view tag) {
    return tag.size() <= 32 && std::ranges::all_of(tag, [](char c) {
             return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-';
           });
  }

  bool isValidLockscreen(const GreeterLockscreen& lockscreen) {
    const auto unit = [](double v) { return std::isfinite(v) && v >= 0.0 && v <= 1.0; };
    const auto ink = [](std::string_view v) {
      return v.empty() || (v.size() == 7 && v[0] == '#' && std::ranges::all_of(v.substr(1), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
      }));
    };
    // One of the names, or logical px (kClockSizeMin to kClockSizeMax of shell/auth/clock_style.h).
    const auto size = [](std::string_view v) {
      if (v.empty() || v == "s" || v == "m" || v == "l" || v == "xl" || v == "fill") {
        return true;
      }
      int px = 0;
      const auto [end, error] = std::from_chars(v.data(), v.data() + v.size(), px);
      return error == std::errc{} && end == v.data() + v.size() && px >= 40 && px <= 600;
    };
    const auto place = [](std::string_view v) {
      if (v.empty()) {
        return true;
      }
      const auto share = [](std::string_view part) {
        int at = -1;
        const auto [end, error] = std::from_chars(part.data(), part.data() + part.size(), at);
        return error == std::errc{} && end == part.data() + part.size() && at >= 0 && at <= 1000;
      };
      const std::size_t comma = v.find(',');
      return comma != std::string_view::npos && share(v.substr(0, comma)) && share(v.substr(comma + 1));
    };
    return isSafeLockscreenId(lockscreen.theme)
        && isSafeLockscreenId(lockscreen.layout)
        && isSafeLockscreenId(lockscreen.clockStyle)
        && size(lockscreen.clockSize)
        && place(lockscreen.clockPlace)
        && (lockscreen.clockWeight == 0 || (lockscreen.clockWeight >= 100 && lockscreen.clockWeight <= 1000))
        && (lockscreen.clockWidth == 0 || (lockscreen.clockWidth >= 25 && lockscreen.clockWidth <= 200))
        && lockscreen.clockRound >= -1 && lockscreen.clockRound <= 100
        && lockscreen.clockSlant >= 0 && lockscreen.clockSlant <= 15
        && (lockscreen.clockMaterial == "solid" || lockscreen.clockMaterial == "glass"
            || lockscreen.clockMaterial == "tint")
        && lockscreen.clockFrost >= 0 && lockscreen.clockFrost <= 100
        && (lockscreen.clockColor == "white" || lockscreen.clockColor == "accent"
            || lockscreen.clockColor == "wallpaper" || lockscreen.clockColor == "gradient"
            || (!lockscreen.clockColor.empty() && ink(lockscreen.clockColor)))
        && ink(lockscreen.clockInkFrom)
        && ink(lockscreen.clockInkTo)
        && unit(lockscreen.blurIntensity)
        && unit(lockscreen.tintIntensity)
        && lockscreen.greetingText.size() <= kGreetingTextBytes
        && std::ranges::none_of(
               lockscreen.greetingText, [](char c) { return static_cast<unsigned char>(c) < 0x20U || c == 0x7F; }
        )
        && isSafeLockscreenId(lockscreen.greetingFont)
        && isSafeLockscreenId(lockscreen.greetingAnimation)
        && (lockscreen.greetingAfter == "stay" || lockscreen.greetingAfter == "fade")
        && (lockscreen.keyboardDesign == "deck" || lockscreen.keyboardDesign == "pocket")
        && (lockscreen.keyboardLook == "soft" || lockscreen.keyboardLook == "dots")
        && (lockscreen.keyboardOpen == "never"
            || lockscreen.keyboardOpen == "touch"
            || lockscreen.keyboardOpen == "click")
        && isSafeLanguageTag(lockscreen.language)
        && (!lockscreen.uiScale.has_value() || (*lockscreen.uiScale >= 0.75 && *lockscreen.uiScale <= 1.5));
  }

  std::optional<GreeterLockscreen> parseLockscreen(const toml::table& root, const std::filesystem::path& path) {
    const toml::table* table = root["lockscreen"].as_table();
    if (table == nullptr) {
      return std::nullopt;
    }
    GreeterLockscreen lockscreen;
    bool ok = true;
    const auto readString = [&](std::string_view key, std::string& out) {
      if (const toml::node* node = table->get(key)) {
        const auto value = node->value<std::string>();
        ok = ok && value.has_value();
        out = value.value_or("");
      }
    };
    const auto readBool = [&](std::string_view key, bool& out) {
      if (const toml::node* node = table->get(key)) {
        const auto value = node->value<bool>();
        ok = ok && value.has_value();
        out = value.value_or(out);
      }
    };
    const auto readInt = [&](std::string_view key, int& out) {
      if (const toml::node* node = table->get(key)) {
        const auto value = node->value<std::int64_t>();
        ok = ok && value.has_value() && *value >= -1000 && *value <= 1000;
        out = static_cast<int>(value.value_or(out));
      }
    };
    const auto readUnit = [&](std::string_view key, double& out) {
      if (const toml::node* node = table->get(key)) {
        const auto value = node->value<double>();
        ok = ok && value.has_value();
        out = value.value_or(out);
      }
    };
    readString("theme", lockscreen.theme);
    readString("layout", lockscreen.layout);
    readString("clock_style", lockscreen.clockStyle);
    readString("clock_size", lockscreen.clockSize);
    readString("clock_place", lockscreen.clockPlace);
    readBool("clock_format_24h", lockscreen.clockFormat24h);
    readBool("clock_seconds", lockscreen.clockSeconds);
    readBool("clock_stacked", lockscreen.clockStacked);
    readBool("clock_depth", lockscreen.clockDepth);
    readInt("clock_weight", lockscreen.clockWeight);
    readInt("clock_width", lockscreen.clockWidth);
    readInt("clock_round", lockscreen.clockRound);
    readInt("clock_slant", lockscreen.clockSlant);
    readString("clock_material", lockscreen.clockMaterial);
    readInt("clock_frost", lockscreen.clockFrost);
    readString("clock_color", lockscreen.clockColor);
    readBool("clock_motion", lockscreen.clockMotion);
    readString("clock_ink_from", lockscreen.clockInkFrom);
    readString("clock_ink_to", lockscreen.clockInkTo);
    readUnit("blur_intensity", lockscreen.blurIntensity);
    readUnit("tint_intensity", lockscreen.tintIntensity);
    readBool("logo", lockscreen.logo);
    readBool("greeting", lockscreen.greeting);
    readString("greeting_text", lockscreen.greetingText);
    readString("greeting_font", lockscreen.greetingFont);
    readString("greeting_animation", lockscreen.greetingAnimation);
    readString("greeting_after", lockscreen.greetingAfter);
    readBool("greeting_on_startup", lockscreen.greetingOnStartup);
    readBool("keyboard", lockscreen.keyboard);
    readString("keyboard_design", lockscreen.keyboardDesign);
    readString("keyboard_look", lockscreen.keyboardLook);
    // A file from before the looks changed keeps the rest of its table.
    if (lockscreen.keyboardLook == "backlit" || lockscreen.keyboardLook == "clear") {
      lockscreen.keyboardLook = GreeterLockscreen{}.keyboardLook;
    }
    readString("keyboard_open", lockscreen.keyboardOpen);
    readString("language", lockscreen.language);
    if (const toml::node* node = table->get("ui_scale")) {
      lockscreen.uiScale = node->value<double>();
      ok = ok && lockscreen.uiScale.has_value();
    }
    if (!ok || !isValidLockscreen(lockscreen)) {
      kLog.warn("{}: invalid [lockscreen] table (ignored)", path.string());
      return std::nullopt;
    }
    return lockscreen;
  }

} // namespace greeter::config
