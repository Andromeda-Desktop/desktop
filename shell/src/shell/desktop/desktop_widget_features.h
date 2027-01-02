#pragma once

#include "config/feature_settings.h"
#include "widgets/placed_widgets.h"

// [desktop_widgets] and [lockscreen_widgets]: for the store's list of features. Both hold desktop widgets.
namespace desktop_settings {

  [[nodiscard]] const andromeda::config::FeatureSettings& desktopWidgetsFeature();
  [[nodiscard]] const andromeda::config::FeatureSettings& lockscreenWidgetsFeature();
  // Knows every type that either section has.
  [[nodiscard]] const widgets::PlacedKind& lockscreenWidgetsKind() noexcept;

} // namespace desktop_settings
