#include "bar/bar_settings_schema.h"
#include "bar/panel_anchor_settings.h"
#include "config/accessibility_settings_schema.h"
#include "config/app_icon_settings.h"
#include "config/feature_settings.h"
#include "config/locale_settings.h"
#include "config/look_settings.h"
#include "config/setup_settings.h"
#include "config/shadow_settings_schema.h"
#include "config/theme_settings_schema.h"
#include "desktop_icons/desktop_icons_settings_schema.h"
#include "dock/dock_settings_schema.h"
#include "launcher/launcher_settings_schema.h"
#include "shell/panel/panel_settings_schema.h"
#include "system/app_launch_settings.h"

#include <array>

namespace andromeda::config {

  std::span<const FeatureSettings* const> featureSettings() {
    static const std::array features{
        &lookFeatureSettings(),
        &localeFeatureSettings(),
        &panelAnchorFeatureSettings(),
        &setupFeatureSettings(),
        &appIconFeatureSettings(),
        &appLaunchFeatureSettings(),
        &shadowFeatureSettings(),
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
