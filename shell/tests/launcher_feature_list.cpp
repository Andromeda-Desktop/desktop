#include "bar/bar_settings_schema.h"
#include "config/accessibility_settings_schema.h"
#include "config/feature_settings.h"
#include "desktop_icons/desktop_icons_settings_schema.h"
#include "dock/dock_settings_schema.h"
#include "idle/idle_settings_schema.h"
#include "launcher/launcher_settings_schema.h"
#include "lockscreen/lockscreen_settings_schema.h"

#include <array>

namespace andromeda::config {

  std::span<const FeatureSettings* const> featureSettings() {
    // The dock's table follows the idle one, the desktop icons' the dock's.
    static const std::array features{
        &barFeatureSettings(),
        &launcherFeatureSettings(),
        &idleFeatureSettings(),
        &dockFeatureSettings(),
        &desktopIconsFeatureSettings(),
        &lockscreenFeatureSettings(),
        &accessibilityFeatureSettings(),
    };
    return features;
  }

} // namespace andromeda::config
