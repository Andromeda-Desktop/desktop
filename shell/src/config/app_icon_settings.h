#pragma once

#include "ui/palette.h"

#include <optional>

struct Config;
namespace andromeda::config {
  struct FeatureSettings;
}

// The tint of app icons: `app_icon_colorize` and `app_icon_color` of [shell].
struct AppIconSettings {
  bool colorize = false;
  std::optional<ColorSpec> color;

  bool operator==(const AppIconSettings&) const = default;
};

// The settings in a loaded config. A reload or a write of any setting ends the reference: do not store it.
[[nodiscard]] const AppIconSettings& appIconSettings(const Config& config);
[[nodiscard]] const andromeda::config::FeatureSettings& appIconFeatureSettings();

// The colour app icons are drawn in, or none while they keep their own.
[[nodiscard]] std::optional<ColorSpec> effectiveAppIconTint(const AppIconSettings& settings);
[[nodiscard]] std::optional<ColorSpec> effectiveAppIconTint(const Config& config);
