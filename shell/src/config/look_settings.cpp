#include "config/look_settings.h"

#include "config/config_types.h"
#include "config/feature_settings.h"
#include "config/schema/ranges.h"

using namespace andromeda::config::schema;

const LookSettings& lookSettings(const Config& config) { return config.shell.features.get<LookSettings>(); }

const andromeda::config::FeatureSettings& lookFeatureSettings() {
  static const Schema<LookSettings> schema = {
      field(
          &LookSettings::cornerRadiusScale, "corner_radius_scale", kCornerRadiusScaleRange,
          RowSpec{
              .kind = RowSpec::Kind::Slider,
              .section = "appearance",
              .group = "surfaces",
              .label = "appearance.corner-roundness",
              .tags = "rounded corners radius",
          }
      ),
      field(
          &LookSettings::borders, "borders",
          RowSpec{
              .section = "appearance",
              .group = "window-borders",
              .label = "appearance.borders",
              .tags = "button card input text box field popup menu dropdown osd outline border flat minimal",
          }
      ),
      field(
          &LookSettings::settingsWindowTranslucent, "settings_window_translucent",
          RowSpec{
              .section = "appearance",
              .group = "glass",
              .label = "shell.settings-window-translucent",
              .tags = "settings window background alpha transparency translucent opacity",
          }
      ),
  };
  static const andromeda::config::FeatureSettings feature =
      andromeda::config::declareKeys<LookSettings>("shell", "look", schema);
  return feature;
}
