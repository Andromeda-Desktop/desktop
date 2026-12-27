#include "bar/bar_overrides.h"
#include "capture/screenshot_settings_schema.h"
#include "config/feature_settings.h"
#include "dock/dock_settings_schema.h"
#include "idle/idle_settings_schema.h"
#include "launcher/launcher_settings_schema.h"
#include "notification/notification_settings_schema.h"
#include "session/session_settings_schema.h"
#include "shell/switcher/window_switcher_settings_schema.h"

#include <array>
#include <vector>

namespace andromeda::config {

  std::span<const FeatureSettings* const> featureSettings() {
    static const std::array features{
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

  std::span<const OverrideHooks* const> overrideHooks() {
    static const std::vector<const OverrideHooks*> hooks = [] {
      std::vector<const OverrideHooks*> all{&barOverrideHooks()};
      for (const FeatureSettings* feature : featureSettings()) {
        all.push_back(&feature->overrides);
      }
      return all;
    }();
    return hooks;
  }

} // namespace andromeda::config
