#include "config/shadow_settings.h"

#include "config/config_types.h"
#include "config/schema/ranges.h"
#include "config/shadow_settings_schema.h"

using namespace andromeda::config::schema;

const ShadowStyle& shadowSettings(const Config& config) { return config.shell.features.get<ShadowStyle>(); }

const Schema<ShadowStyle>& shadowSettingsSchema() {
  static const Schema<ShadowStyle> s = {
      field(
          &ShadowStyle::alpha, "alpha", kUnitRange,
          RowSpec{
              .kind = RowSpec::Kind::Slider,
              .section = "appearance",
              .group = "surfaces",
              .label = "appearance.global-shadow-alpha",
              .title = "shared.shadow-alpha",
              .tags = "shadow opacity",
          }
      ),
  };
  return s;
}

const andromeda::config::FeatureSettings& shadowFeatureSettings() {
  static const andromeda::config::FeatureSettings feature =
      andromeda::config::declareSettings<ShadowStyle>("shell", "shadow", shadowSettingsSchema());
  return feature;
}
