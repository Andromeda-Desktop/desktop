#include "bar/bar_settings_schema.h"
#include "capture/screenshot_settings_schema.h"
#include "config/feature_settings.h"
#include "dock/dock_settings_schema.h"
#include "idle/idle_settings_schema.h"
#include "launcher/launcher_settings_schema.h"
#include "notification/notification_settings_schema.h"
#include "session/session_settings_schema.h"
#include "shell/bar/bar_widget_feature.h"
#include "shell/desktop/desktop_widget_features.h"
#include "shell/switcher/window_switcher_settings_schema.h"
#include "widgets/plugin_setting_specs.h"

#include <array>

namespace andromeda::config {

  std::span<const FeatureSettings* const> featureSettings() {
    static const std::array features{
        &barFeatureSettings(),
        &launcherFeatureSettings(),
        &windowSwitcherFeatureSettings(),
        &screenshotFeatureSettings(),
        &sessionFeatureSettings(),
        &idleFeatureSettings(),
        &notificationFeatureSettings(),
        &dockFeatureSettings(),
    };
    return features;
  }

  std::span<const HeldFeature* const> heldFeatures() {
    static const std::array features{
        &settings::barWidgetsFeature(),
        &settings::pluginSettingsFeature(),
        &desktop_settings::desktopWidgetsFeature(),
        &desktop_settings::lockscreenWidgetsFeature(),
    };
    return features;
  }

} // namespace andromeda::config
