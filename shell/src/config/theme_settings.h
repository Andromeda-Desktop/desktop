#pragma once

#include "config/enum_option.h"

#include <cstdint>
#include <string>

struct Config;

// [theme]
enum class ThemeMode : std::uint8_t {
  Dark = 0,
  Light = 1,
  Auto = 2,
};

constexpr EnumOption<ThemeMode> kThemeModes[] = {
    {ThemeMode::Dark, "dark", "settings.options.theme.mode.dark"},
    {ThemeMode::Light, "light", "settings.options.theme.mode.light"},
    {ThemeMode::Auto, "auto", "common.states.auto"},
};

// Where the system accent comes from: the desktop theme, the wallpaper, or theme-overrides.toml [values.dark|light]
// accent. The shell sends the result to the compositor's "style" layer (appearance.accent).
enum class AccentSource : std::uint8_t {
  Theme = 0,
  Wallpaper = 1,
  Custom = 2,
};

constexpr EnumOption<AccentSource> kAccentSources[] = {
    {AccentSource::Theme, "theme", "settings.options.theme.accent-source.theme"},
    {AccentSource::Wallpaper, "wallpaper", "settings.options.theme.accent-source.wallpaper"},
    {AccentSource::Custom, "custom", "settings.options.theme.accent-source.custom"},
};

// Andromeda's own light/dark mode. `follow` tracks [theme].mode, which always drives apps
// (the GTK color scheme); the other values pin the shell independently.
enum class ShellThemeMode : std::uint8_t {
  Follow = 0,
  Dark = 1,
  Light = 2,
  Auto = 3,
};

constexpr EnumOption<ShellThemeMode> kShellThemeModes[] = {
    {ShellThemeMode::Follow, "follow", "settings.options.theme.shell-mode.follow"},
    {ShellThemeMode::Dark, "dark", "settings.options.theme.mode.dark"},
    {ShellThemeMode::Light, "light", "settings.options.theme.mode.light"},
    {ShellThemeMode::Auto, "auto", "common.states.auto"},
};

struct ThemeConfig {
  ThemeMode mode = ThemeMode::Light; // the shell is the system scheme; another client changing it is adopted
  ShellThemeMode shellMode = ShellThemeMode::Follow;
  bool pureBlackDark = false;
  bool toolkitThemes = true; // GTK, Qt, KDE and fcitx5 colors from the design tokens (toolkit_theme_files)
  AccentSource accentSource = AccentSource::Theme;
  std::string desktopTheme; // desktop theme folder id; empty: the built-in tokens

  bool operator==(const ThemeConfig&) const = default;
};

// The theme mode Andromeda's own surfaces run in, still expressed as a ThemeMode so `auto`
// keeps resolving against the day/night schedule.
[[nodiscard]] constexpr ThemeMode shellThemeMode(const ThemeConfig& theme) noexcept {
  switch (theme.shellMode) {
  case ShellThemeMode::Dark:
    return ThemeMode::Dark;
  case ShellThemeMode::Light:
    return ThemeMode::Light;
  case ShellThemeMode::Auto:
    return ThemeMode::Auto;
  case ShellThemeMode::Follow:
    break;
  }
  return theme.mode;
}

// The [theme] settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const ThemeConfig& themeSettings(const Config& config);
