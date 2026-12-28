#include "desktop_icons/desktop_icons_settings.h"

#include "config/config_types.h"
#include "desktop_icons/desktop_icons_settings_schema.h"

#include <cstdint>

using namespace andromeda::config::schema;

const DesktopIconsConfig& desktopIconsSettings(const Config& config) {
  return config.features.get<DesktopIconsConfig>();
}

const Schema<DesktopIconsConfig>& desktopIconsSettingsSchema() {
  static constexpr Range<std::int64_t> kIconSizes{48, 80, 16};
  static const Schema<DesktopIconsConfig> s = {
      field(
          &DesktopIconsConfig::enabled, "enabled",
          RowSpec{.section = "desktop", .group = "icons", .label = "desktop.icons", .tags = "desktop icons files shortcuts"}
      ),
      enumField(
          &DesktopIconsConfig::startCorner, "start_corner", kDesktopIconsCorners,
          RowSpec{.kind = RowSpec::Kind::Select, .section = "desktop", .group = "icons",
                  .label = "desktop.icons-start-corner", .tags = "desktop icons corner arrange", .segmented = true}
      ),
      field(
          &DesktopIconsConfig::iconSize, "icon_size", kIconSizes,
          RowSpec{.kind = RowSpec::Kind::Slider, .section = "desktop", .group = "icons", .label = "desktop.icons-size",
                  .tags = "desktop icons size small medium large", .integer = true, .suffix = "px",
                  .range = {48.0, 80.0, 16.0}}
      ),
      field(
          &DesktopIconsConfig::stacks, "stacks",
          RowSpec{.section = "desktop", .group = "icons", .label = "desktop.icons-stacks",
                  .tags = "desktop icons stacks group kind"}
      ),
      field(
          &DesktopIconsConfig::snapToGrid, "snap_to_grid",
          RowSpec{.section = "desktop", .group = "icons", .label = "desktop.icons-snap-to-grid",
                  .tags = "desktop icons grid align free position"}
      ),
  };
  return s;
}

const andromeda::config::FeatureSettings& desktopIconsFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = andromeda::config::declareSettings<DesktopIconsConfig>(
      andromeda::config::RootPlace::AfterStore, "desktop_icons", desktopIconsSettingsSchema()
  );
  return feature;
}
