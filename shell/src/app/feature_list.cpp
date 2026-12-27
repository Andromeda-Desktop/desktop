#include "capture/screenshot_settings_schema.h"
#include "config/feature_settings.h"
#include "launcher/launcher_settings_schema.h"
#include "session/session_settings_schema.h"
#include "shell/switcher/window_switcher_settings_schema.h"

#include <array>

namespace andromeda::config {

  std::span<const FeatureSettings* const> featureSettings() {
    static const std::array features{
        &launcherFeatureSettings(),
        &windowSwitcherFeatureSettings(),
        &screenshotFeatureSettings(),
        &sessionFeatureSettings(),
    };
    return features;
  }

} // namespace andromeda::config
