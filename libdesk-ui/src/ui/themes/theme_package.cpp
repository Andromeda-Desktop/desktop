#include "ui/themes/theme_package.h"

#include "ui/themes/theme_store.h"

// Only this file includes toml++: header-only, parse errors come back as values.
#define TOML_HEADER_ONLY 1
#define TOML_EXCEPTIONS 0
#include "protocols/toml.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <utility>

namespace desk::themes {

  namespace {

    constexpr std::array<std::pair<Theme, std::string_view>, 4> kBuiltinThemes{{{Theme::System, "system"},
                                                                                {Theme::Light, "light"},
                                                                                {Theme::Dark, "dark"},
                                                                                {Theme::Amoled, "amoled"}}};

  } // namespace

  std::optional<Theme> builtinTheme(std::string_view id) {
    for (const auto& [theme, name] : kBuiltinThemes) {
      if (name == id) {
        return theme;
      }
    }
    return std::nullopt;
  }

  bool isThemeId(std::string_view id) {
    auto lowerOrDigit = [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); };
    return !id.empty() && id.size() <= 64 && lowerOrDigit(id[0])
           && std::ranges::all_of(id, [&](char c) { return lowerOrDigit(c) || c == '-' || c == '_'; });
  }

  std::variant<ThemePackage, ThemeError> parseThemePackage(std::string_view text) {
    toml::parse_result parsed = toml::parse(text);
    if (!parsed) {
      const toml::parse_error& e = parsed.error();
      return ThemeError{std::string(e.description()), static_cast<int>(e.source().begin.line)};
    }
    const toml::table& root = parsed.table();
    auto failAt = [](const toml::node& n, std::string message) {
      return ThemeError{std::move(message), static_cast<int>(n.source().begin.line)};
    };
    // Unknown keys are errors, so a typo in a hand-made or generated theme shows up at once.
    for (const auto& [key, node] : root) {
      if (key != "name" && key != "font" && key != "light" && key != "dark") {
        return failAt(node, "unknown key \"" + std::string(key.str()) + "\"");
      }
    }
    ThemePackage theme;
    const toml::node* nameNode = root.get("name");
    if (nameNode == nullptr) {
      return ThemeError{"name is required", 0};
    }
    const auto name = nameNode->value_exact<std::string>();
    if (!name || name->empty()) {
      return failAt(*nameNode, "name must be a non-empty string");
    }
    theme.name = *name;
    if (const toml::node* font = root.get("font")) {
      const auto v = font->value_exact<std::string>();
      if (!v) {
        return failAt(*font, "font must be a string");
      }
      theme.font = *v;
    }
    for (const auto& [schemeName, anchors] : {std::pair{"light", &theme.light}, std::pair{"dark", &theme.dark}}) {
      const toml::node* scheme = root.get(schemeName);
      if (scheme == nullptr || !scheme->is_table()) {
        return scheme == nullptr ? ThemeError{"[" + std::string(schemeName) + "] with surface, text and accent is required", 0}
                                 : failAt(*scheme, "[" + std::string(schemeName) + "] must be a table");
      }
      const toml::table& t = *scheme->as_table();
      for (const auto& [key, node] : t) {
        if (key != "surface" && key != "text" && key != "accent" && key != "palette") {
          return failAt(node, "unknown key \"" + std::string(schemeName) + "." + std::string(key.str()) + "\"");
        }
      }
      const auto hexColor = [](const toml::node& n) -> std::optional<std::uint32_t> {
        const auto v = n.value_exact<std::string>();
        const bool hex = v && v->size() == 7 && (*v)[0] == '#'
                         && std::ranges::all_of(v->substr(1), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; });
        return hex ? std::optional(static_cast<std::uint32_t>(std::stoul(v->substr(1), nullptr, 16))) : std::nullopt;
      };
      for (const auto& [key, out] : {std::pair{"surface", &anchors->surface}, std::pair{"text", &anchors->text},
                                     std::pair{"accent", &anchors->accent}}) {
        const std::string where = std::string(schemeName) + "." + key;
        const toml::node* n = t.get(key);
        if (n == nullptr) {
          return failAt(*scheme, where + " is required");
        }
        const auto colour = hexColor(*n);
        if (!colour) {
          return failAt(*n, where + " must be a colour like \"#1e1e2e\"");
        }
        *out = *colour;
      }
      if (const toml::node* n = t.get("palette")) {
        const std::string where = std::string(schemeName) + ".palette";
        const toml::array* list = n->as_array();
        if (list == nullptr || list->size() != 16) {
          return failAt(*n, where + " must list 16 colours (ANSI 0-15)");
        }
        std::array<std::uint32_t, 16> palette{};
        for (std::size_t i = 0; i < palette.size(); ++i) {
          const auto colour = hexColor(*list->get(i));
          if (!colour) {
            return failAt(*list->get(i), where + " entries must be colours like \"#1e1e2e\"");
          }
          palette[i] = *colour;
        }
        anchors->palette = palette;
      }
    }
    return theme;
  }

  std::uint32_t mix(std::uint32_t a, std::uint32_t b, float t) {
    std::uint32_t out = 0;
    for (int shift = 0; shift <= 16; shift += 8) {
      const float ca = static_cast<float>((a >> shift) & 0xFF);
      const float cb = static_cast<float>((b >> shift) & 0xFF);
      out |= static_cast<std::uint32_t>(std::lround(ca + (cb - ca) * t)) << shift;
    }
    return out;
  }

  std::uint32_t over(const Color& c, std::uint32_t background) {
    auto byte = [](float v) { return static_cast<std::uint32_t>(std::lround(std::clamp(v, 0.0F, 1.0F) * 255.0F)); };
    return mix(background, (byte(c.r) << 16) | (byte(c.g) << 8) | byte(c.b), c.a);
  }

  std::vector<ThemeChoice> themeChoices(const ThemeStore& store) {
    std::vector<ThemeChoice> out{{"system", "Andromeda", Theme::System},
                                 {"light", "Light", Theme::Light},
                                 {"dark", "Dark", Theme::Dark},
                                 {"amoled", "AMOLED", Theme::Amoled}};
    for (const ThemeEntry& entry : store.entries()) {
      if (const ThemePackage* package = store.find(entry.id)) {
        out.push_back({entry.id, package->name, *package});
      }
    }
    return out;
  }

  ThemeSpec resolveTheme(std::string_view id, const ThemeStore& themes) {
    if (const auto builtin = builtinTheme(id)) {
      return *builtin;
    }
    if (const ThemePackage* package = themes.find(id)) {
      return *package;
    }
    return Theme::System;
  }

  Color themeColor(Theme theme, ColorRole role) {
    switch (theme) {
    case Theme::System: return colorForRole(role);
    case Theme::Light: return colorForRole(role, tokenPalette(true));
    case Theme::Dark: return colorForRole(role, tokenPalette(false));
    case Theme::Amoled:
      return role == ColorRole::View ? Color{0.0F, 0.0F, 0.0F, 1.0F} : colorForRole(role, tokenPalette(false));
    }
    return colorForRole(role);
  }

  Color roleColor(const ThemeSpec& spec, ColorRole role) {
    if (const auto* builtin = std::get_if<Theme>(&spec)) {
      return themeColor(*builtin, role);
    }
    return colorForRole(role, tokenPalette(isResolvedLightTheme()));
  }

  ThemePalette themePalette(const ThemeSpec& spec) {
    if (const auto* package = std::get_if<ThemePackage>(&spec)) {
      const ThemeAnchorSet& a = isResolvedLightTheme() ? package->light : package->dark;
      std::optional<std::array<Color, 16>> ansi;
      if (a.palette) {
        ansi.emplace();
        std::ranges::transform(*a.palette, ansi->begin(), [](std::uint32_t c) { return rgbHex(c); });
      }
      return deriveThemePalette({.surface = rgbHex(a.surface), .text = rgbHex(a.text), .accent = rgbHex(a.accent), .ansi = ansi});
    }
    const Theme theme = std::get<Theme>(spec);
    const std::uint32_t view = over(themeColor(theme, ColorRole::View), 0);
    auto opaque = [&](ColorRole role) { return rgbHex(over(themeColor(theme, role), view)); };
    return deriveThemePalette({.surface = rgbHex(view), .text = opaque(ColorRole::Label1), .accent = opaque(ColorRole::Accent)});
  }

} // namespace desk::themes
