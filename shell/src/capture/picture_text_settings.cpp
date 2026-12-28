#include "capture/picture_text_settings.h"

#include "capture/picture_text_settings_schema.h"
#include "config/config_types.h"

using namespace andromeda::config::schema;

const PictureTextConfig& pictureTextSettings(const Config& config) {
  return config.shell.features.get<PictureTextConfig>();
}

const Schema<PictureTextConfig>& pictureTextSettingsSchema() {
  static const Schema<PictureTextConfig> s = {
      field(&PictureTextConfig::keepLineBreaks, "keep_line_breaks"),
      field(&PictureTextConfig::selectInViewer, "select_in_viewer"),
  };
  return s;
}

const andromeda::config::FeatureSettings& pictureTextFeatureSettings() {
  static const andromeda::config::FeatureSettings feature = andromeda::config::declareSettings<PictureTextConfig>(
      "shell", "picture_text", "screenshot", pictureTextSettingsSchema()
  );
  return feature;
}
