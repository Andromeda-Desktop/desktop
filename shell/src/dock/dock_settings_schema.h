#pragma once

#include "config/feature_settings.h"
#include "dock/dock_settings.h"

namespace andromeda::config::schema {

  inline constexpr Range<std::int64_t> kDockIconSizeRange{16, 128, 1};
  inline constexpr Range<std::int64_t> kDockRadiusRange{0, 80, 1}; // radius + each corner
  inline constexpr Range<float> kDockMagnificationScaleRange{1.0F, 2.0F, 0.05F};

} // namespace andromeda::config::schema

// How [dock] is stored: for the settings window's rows and the store's list of features. Code that only reads the
// settings includes dock_settings.h.
[[nodiscard]] const andromeda::config::schema::Schema<DockSettings>& dockSettingsSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& dockFeatureSettings();
