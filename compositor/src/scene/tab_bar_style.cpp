#include "scene/tab_bar_style.h"

namespace andromeda {

  TabBarStyle resolveTabBarStyle(const Config& config) {
    const Config::Appearance::TabBar& bar = config.appearance.tabBar;
    const Config::Appearance& look = config.appearance;
    return {
        .look = bar.style,
        .position = bar.position,
        .height = scaledChrome(look, bar.height),
        .font = bar.font,
        .ui = look.uiScale,
        .padding = scaledChrome(look, bar.padding),
        .tabGap = scaledChrome(look, bar.tabGap),
        .cornerRadius = bar.cornerRadius >= 0 ? scaledChrome(look, bar.cornerRadius) : windowCornerRadius(look, false),
        .titleAlign = bar.titleAlign,
        .colors = config.colors.tabBar,
    };
  }

} // namespace andromeda
