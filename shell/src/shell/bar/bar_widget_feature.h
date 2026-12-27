#pragma once

#include "config/feature_settings.h"

// [widget.<name>], the bar widgets: for the store's list of features.
namespace settings {

  [[nodiscard]] const andromeda::config::HeldFeature& barWidgetsFeature();

} // namespace settings
