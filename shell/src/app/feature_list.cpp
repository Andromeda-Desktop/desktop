#include "config/feature_settings.h"
#include "launcher/launcher_settings_schema.h"

#include <array>

namespace andromeda::config {

  std::span<const FeatureSettings* const> featureSettings() {
    static const std::array features{
        &launcherFeatureSettings(),
    };
    return features;
  }

} // namespace andromeda::config
