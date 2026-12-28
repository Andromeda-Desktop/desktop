#include "shell/hot_corners/hot_corners_settings.h"

#include "config/config_types.h"
#include "config/schema/ranges.h"
#include "shell/hot_corners/hot_corners_settings_schema.h"

using namespace andromeda::config::schema;

const HotCornersConfig& hotCornersSettings(const Config& config) { return config.features.get<HotCornersConfig>(); }

const Schema<HotCornersConfig>& hotCornersSettingsSchema() {
  static const Schema<HotCornersConfig::Corner> cornerSchema = {
      field(&HotCornersConfig::Corner::action, "action"),
      field(&HotCornersConfig::Corner::command, "command"),
  };
  static const Schema<HotCornersConfig> s = {
      field(
          &HotCornersConfig::enabled, "enabled",
          RowSpec{
              .section = "windows",
              .group = "hot-corners",
              .label = "desktop.hot-corners-enabled",
              .tags = "hot corners trigger mouse edge screen",
          }
      ),
      field(
          &HotCornersConfig::delayMs, "delay_ms", kHotCornersDelayMsRange,
          RowSpec{
              .kind = RowSpec::Kind::Slider,
              .section = "windows",
              .group = "hot-corners",
              .label = "desktop.hot-corners-delay-ms",
              .tags = "hot corners delay hold ms timeout",
              .integer = true,
              .suffix = "ms",
          }
      ),
      subTable(&HotCornersConfig::topLeft, "top_left", cornerSchema),
      subTable(&HotCornersConfig::topRight, "top_right", cornerSchema),
      subTable(&HotCornersConfig::bottomLeft, "bottom_left", cornerSchema),
      subTable(&HotCornersConfig::bottomRight, "bottom_right", cornerSchema),
  };
  return s;
}

const andromeda::config::FeatureSettings& hotCornersFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = andromeda::config::declareSettings<HotCornersConfig>(
      andromeda::config::RootPlace::AfterStore, "hot_corners", hotCornersSettingsSchema()
  );
  return feature;
}
