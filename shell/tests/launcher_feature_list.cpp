#include "bar/bar_settings_schema.h"
#include "config/accessibility_settings_schema.h"
#include "config/feature_settings.h"
#include "config/theme_settings_schema.h"
#include "desktop_icons/desktop_icons_settings_schema.h"
#include "dock/dock_settings_schema.h"
#include "launcher/launcher_settings_schema.h"
#include "shell/panel/panel_settings_schema.h"

#include <array>

namespace andromeda::config {

  std::span<const FeatureSettings* const> featureSettings() {
    static const std::array features{
        &barFeatureSettings(),
        &panelFeatureSettings(),
        &launcherFeatureSettings(),
        &accessibilityFeatureSettings(),
        &themeFeatureSettings(),
        &dockFeatureSettings(),
        &desktopIconsFeatureSettings(),
    };
    return features;
  }

} // namespace andromeda::config
