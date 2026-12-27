#pragma once

#include "bar/bar_settings.h"
#include "config/feature_settings.h"
#include "config/schema/ranges.h"

namespace andromeda::config::schema {

  inline constexpr Range<float> kBarFontScaleRange{0.2F, 2.5F, 0.01F};
  inline constexpr Range<float> kBarCapsuleBorderWidthRange{0.0F, 8.0F, 0.5F};
  inline constexpr Range<std::int64_t> kBarCapsuleAccordionMsRange{0, 2000, 25};

} // namespace andromeda::config::schema

// How [bar] is stored: for the settings window's rows and the store's list of features. Code that only reads the
// settings includes bar_settings.h.
//
// Every BarConfig field except name and position: the base bar (read and write) and the resolved bar each monitor
// table is written as.
[[nodiscard]] const andromeda::config::schema::Schema<BarConfig>& barFieldsSchema();
// What a monitor table sets, for reading only.
[[nodiscard]] const andromeda::config::schema::Schema<BarMonitorOverride>& barMonitorOverrideSchema();
[[nodiscard]] const andromeda::config::FeatureSettings& barFeatureSettings();
