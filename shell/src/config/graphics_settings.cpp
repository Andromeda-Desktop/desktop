#include "config/graphics_settings.h"

#include "config/config_types.h"
#include "config/feature_settings.h"

using namespace andromeda::config::schema;

const GraphicsSettings& graphicsSettings(const Config& config) { return config.shell.features.get<GraphicsSettings>(); }

const andromeda::config::FeatureSettings& graphicsFeatureSettings() {
  static const Schema<GraphicsSettings> schema = {
      field(&GraphicsSettings::sharedGlContext, "shared_gl_context"),
      field(&GraphicsSettings::disableMipmaps, "disable_mipmaps"),
  };
  static const andromeda::config::FeatureSettings feature =
      andromeda::config::declareKeys<GraphicsSettings>("shell", "graphics", schema);
  return feature;
}
