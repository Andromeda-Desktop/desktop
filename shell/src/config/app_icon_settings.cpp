#include "config/app_icon_settings.h"

#include "config/config_types.h"
#include "config/feature_settings.h"
#include "ui/app_icon_colorization.h"

using namespace andromeda::config::schema;

const AppIconSettings& appIconSettings(const Config& config) { return config.shell.features.get<AppIconSettings>(); }

const andromeda::config::FeatureSettings& appIconFeatureSettings() {
  static const Schema<AppIconSettings> schema = {
      field(
          &AppIconSettings::colorize, "app_icon_colorize",
          RowSpec{.section = "appearance", .group = "icons", .tags = "tint all application icons"}
      ),
      colorSpecField(&AppIconSettings::color, "app_icon_color", /*alwaysEmit=*/false),
  };
  static const andromeda::config::FeatureSettings feature =
      andromeda::config::declareKeys<AppIconSettings>("shell", "app-icons", schema);
  return feature;
}

std::optional<ColorSpec> effectiveAppIconTint(const AppIconSettings& settings) {
  if (!settings.colorize) {
    return std::nullopt;
  }
  return settings.color.value_or(defaultAppIconColorizationTint());
}

std::optional<ColorSpec> effectiveAppIconTint(const Config& config) {
  return effectiveAppIconTint(appIconSettings(config));
}
