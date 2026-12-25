#pragma once

#include "render/core/color.h"
#include "ui/palette.h"
#include "ui/theme_palette.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace desk::themes {

  class ThemeStore;

  enum class Theme : std::uint8_t { System, Light, Dark, Amoled };
  // The built-in theme an id names ("system", "light", "dark", "amoled").
  [[nodiscard]] std::optional<Theme> builtinTheme(std::string_view id);
  // A theme id is a built-in name or a package folder name: [a-z0-9][a-z0-9_-]*, at most 64 bytes.
  [[nodiscard]] bool isThemeId(std::string_view id);

  struct ThemeError {
    std::string message;
    int line = 0; // 1-based; 0 when the error has no position
    bool operator==(const ThemeError&) const = default;
  };

  // 0xRRGGBB colours a theme author picks for one scheme.
  struct ThemeAnchorSet {
    std::uint32_t surface = 0;
    std::uint32_t text = 0;
    std::uint32_t accent = 0;
    std::optional<std::array<std::uint32_t, 16>> palette; // ANSI 0-15; derived from the anchors when absent
    bool operator==(const ThemeAnchorSet&) const = default;
  };

  // <XDG_DATA_HOME>/andromeda/themes/<id>/theme.toml. Light and dark twins are both required.
  struct ThemePackage {
    std::string name;
    ThemeAnchorSet light;
    ThemeAnchorSet dark;
    std::string font; // empty: the user's font
    struct Shader {
      std::string source; // scene.glsl beside theme.toml
      bool operator==(const Shader&) const = default;
    };
    struct Picture {
      std::string path;       // background.<png|jpg|jpeg|webp|jxl|avif> beside theme.toml
      std::int64_t stamp = 0; // file mtime, so an edited picture reloads
      bool operator==(const Picture&) const = default;
    };
    std::variant<std::monostate, Shader, Picture> backdrop; // drawn behind the whole window
    bool operator==(const ThemePackage&) const = default;
  };

  [[nodiscard]] std::variant<ThemePackage, ThemeError> parseThemePackage(std::string_view text);

  // A built-in theme or an installed package; a package follows the desktop's light or dark scheme.
  using ThemeSpec = std::variant<Theme, ThemePackage>;

  // A colour role under a built-in theme: System follows the desktop scheme, AMOLED is Dark on pure black.
  [[nodiscard]] Color themeColor(Theme theme, ColorRole role);
  // A role the theme's derived palette has no colour for: the built-in theme's, else the desktop scheme's token.
  [[nodiscard]] Color roleColor(const ThemeSpec& theme, ColorRole role);
  // The colours of a theme, derived from its view, label and accent anchors.
  [[nodiscard]] ThemePalette themePalette(const ThemeSpec& theme);
  // The theme an id names; an unknown id falls back to System.
  [[nodiscard]] ThemeSpec resolveTheme(std::string_view id, const ThemeStore& themes);

  struct ThemeChoice {
    std::string id;
    std::string name;
    ThemeSpec spec;
  };
  // The built-in themes, then the valid packages, in tile order.
  [[nodiscard]] std::vector<ThemeChoice> themeChoices(const ThemeStore& store);

  [[nodiscard]] inline bool hasScene(const ThemeSpec& theme) {
    const auto* package = std::get_if<ThemePackage>(&theme);
    return package != nullptr && !std::holds_alternative<std::monostate>(package->backdrop);
  }

  // a * (1 - t) + b * t per 0xRRGGBB channel.
  [[nodiscard]] std::uint32_t mix(std::uint32_t a, std::uint32_t b, float t);
  // A translucent colour composited over the 0xRRGGBB background.
  [[nodiscard]] std::uint32_t over(const Color& c, std::uint32_t background);

} // namespace desk::themes
