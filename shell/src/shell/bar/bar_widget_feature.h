#pragma once

#include "config/feature_settings.h"

// [widget.<name>], the bar widgets (bar/bar_widget_config.h): for the store's list of features.
namespace settings {

  [[nodiscard]] const andromeda::config::FeatureSettings& barWidgetsFeature();

} // namespace settings
