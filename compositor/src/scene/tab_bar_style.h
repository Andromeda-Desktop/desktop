#pragma once

#include "settings/appearance_settings.h"

#include <string>

namespace andromeda {

  struct Config;

  // Everything about how a tab bar looks, resolved from [appearance.tab_bar] and [colors.tab_bar]: lengths at
  // appearance.ui_scale, the font at its own size. The bar draws from this alone, so its drawing never reads the global
  // configuration.
  struct TabBarStyle {
    TabBarLook look = TabBarLook::Titles;
    TabBarPosition position = TabBarPosition::Top;
    int height = 24;
    std::string font = "sans 10";
    // appearance.ui_scale, for the font and the bar's fixed sizes.
    double ui = 1.0;
    int padding = 8;
    int tabGap = 2;
    // Already resolved: never -1.
    int cornerRadius = 0;
    TitleAlign titleAlign = TitleAlign::Center;
    ColorSettings::TabBar colors;
    bool operator==(const TabBarStyle&) const = default;
  };

  [[nodiscard]] TabBarStyle resolveTabBarStyle(const Config& config);

} // namespace andromeda
